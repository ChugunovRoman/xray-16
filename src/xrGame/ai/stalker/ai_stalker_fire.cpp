////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_stalker_fire.cpp
//	Created 	: 25.02.2003
//  Modified 	: 25.02.2003
//	Author		: Dmitriy Iassenev
//	Description : Fire and enemy parameters for monster "Stalker"
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "stalker_combat_planner.h"
#include "xrCore/Threading/TaskManager.hpp"
#include <chrono>
#include <optional>
#include <deque>
#include <shared_mutex>
#include <memory>
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
#include <xmmintrin.h>
#endif
#include "ai_stalker.h"
#include "MutantEvolution.h"
#include "ai_stalker_impl.h"
#include "script_entity_action.h"
#include "Inventory.h"
#include "ef_storage.h"
#include "stalker_decision_space.h"
#include "script_game_object.h"
#include "CustomZone.h"
#include "Include/xrRender/KinematicsAnimated.h"
#include "agent_manager.h"
#include "stalker_animation_manager.h"
#include "stalker_planner.h"
#include "ef_pattern.h"
#include "memory_manager.h"
#include "hit_memory_manager.h"
#include "enemy_manager.h"
#include "item_manager.h"
#include "stalker_movement_manager_smart_cover.h"
#include "EntityCondition.h"
#include "sound_player.h"
#include "cover_point.h"
#include "agent_member_manager.h"
#include "agent_location_manager.h"
#include "danger_cover_location.h"
#include "object_handler_planner.h"
#include "object_handler_space.h"
#include "visual_memory_manager.h"
#include "Weapon.h"
#include "ai_stalker_space.h"
#include "EffectorShot.h"
#include "BoneProtections.h"
#include "RadioactiveZone.h"
#include "restricted_object.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "Missile.h"
#include "xrPhysics/IPHWorld.h"
#include "stalker_animation_names.h"
#include "agent_corpse_manager.h"
#include "CharacterPhysicsSupport.h"
#include "stalker_planner.h"
#include "stalker_decision_space.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"
#include "Inventory.h"
#include "trajectories.h"
#include "addon_api_character.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrEngine/IGame_Persistent.h"
#include "xrEngine/xr_collide_form.h"
#include "xrCDB/Frustum.h"
#include "xrCDB/xrCDB.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "xrMaterialSystem/GameMtlRayFilter.h"
#include "Actor.h"
#include "game_type.h"
#include "npc_cpp_profile.h"
#include <algorithm>

using namespace StalkerSpace;

static float const DANGER_DISTANCE = 3.f;
static u32 const DANGER_INTERVAL = 120000;

static float const PRECISE_DISTANCE = 2.5f;
static float const FLOOR_DISTANCE = 2.f;
static float const NEAR_DISTANCE = 2.5f;
static u32 const FIRE_MAKE_SENSE_INTERVAL = 10000;

//static float const min_throw_distance = 10.f;

float CAI_Stalker::GetWeaponAccuracy() const
{
    float base = PI / 180.f;

    //влияние ранга на меткость
    base *= m_fRankDisperison * mutant_evolution::psy_dog_shot_factor(*this);

    // GW 2026-11-15: a scope on the weapon. The accuracy of an NPC depended only on his rank and posture, so a
    // scoped rifle gave him nothing ("наш с прицелом мазал, а бандит с обычной пушкой попадал").
    if (m_disp_scope_k != 1.f)
    {
        const CWeapon* weapon = smart_cast<const CWeapon*>(inventory().ActiveItem());
        if (weapon && weapon->IsScopeAttached())
            base *= m_disp_scope_k;
    }

    // GW 2026-12-29: a pistol. Novices carry nothing else, and with their spread they hardly ever hurt anybody.
    if (m_disp_pistol_k != 1.f)
    {
        const CWeapon* weapon = smart_cast<const CWeapon*>(inventory().ActiveItem());
        if (weapon && StalkerSpace::convert_weapon_type(weapon->ef_weapon_type()) == StalkerSpace::WeaponTypes::Pistol)
            base *= m_disp_pistol_k;
    }

    if (!movement().path_completed())
    {
        if (movement().movement_type() == eMovementTypeWalk)
        {
            if (movement().body_state() == eBodyStateStand)
                return (base * m_disp_walk_stand);
            else
                return (base * m_disp_walk_crouch);
        }
        else if (movement().movement_type() == eMovementTypeRun)
        {
            if (movement().body_state() == eBodyStateStand)
                return (base * m_disp_run_stand);
            else
                return (base * m_disp_run_crouch);
        }
    }

    if (movement().body_state() == eBodyStateStand)
    {
        if (zoom_state())
            return (base * m_disp_stand_stand);
        else
            return (base * m_disp_stand_stand_zoom);
    }
    else if (zoom_state())
        return (base * m_disp_stand_crouch);
    else
        return (base * m_disp_stand_crouch_zoom);
}

void CAI_Stalker::g_fireParams(const CHudItem* pHudItem, Fvector& P, Fvector& D)
{
    if (mutant_evolution::controlled_stalker(*this) && g_Alive())
    {
        P = eye_matrix.c;
        D = eye_matrix.k;
        return;
    }
    //.	VERIFY				(inventory().ActiveItem());
    if (!inventory().ActiveItem())
    {
#ifdef DEBUG
        Msg("! CAI_Stalker::g_fireParams() : VERIFY(inventory().ActiveItem())");
#endif // DEBUG
        P = Position();
        D = Fvector().set(0.f, 0.f, 1.f);
        return;
    }

    CWeapon* weapon = smart_cast<CWeapon*>(inventory().ActiveItem());
    if (!weapon)
    {
        CMissile* missile = smart_cast<CMissile*>(inventory().ActiveItem());
        if (missile)
        {
            update_throw_params();
            P = m_throw_position;
            D = Fvector().set(m_throw_velocity).normalize();
            VERIFY(!fis_zero(D.square_magnitude()));
            return;
        }

        P = eye_matrix.c;
        D = eye_matrix.k;

        if (weapon_shot_effector().IsActive())
            D = weapon_shot_effector_direction(D);

        VERIFY(!fis_zero(D.square_magnitude()));
        return;
    }

    if (!g_Alive())
    {
        P = weapon->get_LastFP();
        D = weapon->get_LastFD();
        VERIFY(!fis_zero(D.square_magnitude()));
        return;
    }

    if (!animation().script_animations().empty() || animation().global_selector())
    {
        P = weapon->get_LastFP();

        if (sniper_fire_mode())
            D.setHP(-movement().m_head.target.yaw, -movement().m_head.target.pitch);
        else
            D = weapon->get_LastFD();
        VERIFY(!fis_zero(D.square_magnitude()));

        return;
    }

    switch (movement().body_state())
    {
    case eBodyStateStand:
    {
        if (movement().movement_type() == eMovementTypeStand)
        {
            P = eye_matrix.c;
            D = eye_matrix.k;
            if (weapon_shot_effector().IsActive())
                D = weapon_shot_effector_direction(D);
            VERIFY(!fis_zero(D.square_magnitude()));
        }
        else
        {
            D.setHP(-movement().m_head.current.yaw, -movement().m_head.current.pitch);
            if (weapon_shot_effector().IsActive())
                D = weapon_shot_effector_direction(D);
            Center(P);
            P.mad(D, .5f);
            P.y += .50f;
            VERIFY(!fis_zero(D.square_magnitude()));
        }

        if (sniper_fire_mode())
            D.setHP(-movement().m_head.target.yaw, -movement().m_head.target.pitch);

        return;
    }
    case eBodyStateCrouch:
    {
        P = eye_matrix.c;
        D = eye_matrix.k;
        if (weapon_shot_effector().IsActive())
            D = weapon_shot_effector_direction(D);

        VERIFY(!fis_zero(D.square_magnitude()));

        if (sniper_fire_mode())
            D.setHP(-movement().m_head.target.yaw, -movement().m_head.target.pitch);

        return;
    }
    default: NODEFAULT;
    }

#ifdef DEBUG
    P = weapon->get_LastFP();
    D = weapon->get_LastFD();
    VERIFY(!fis_zero(D.square_magnitude()));
#endif
}

void CAI_Stalker::g_WeaponBones(int& L, int& R1, int& R2)
{
    int r_hand, r_finger2, l_finger1;
    CObjectHandler::weapon_bones(r_hand, r_finger2, l_finger1);
    R1 = r_hand;
    R2 = r_finger2;
    if (!animation().script_animations().empty() && animation().script_animations().front().hand_usage())
        L = R2;
    else
        L = l_finger1;
}

void CAI_Stalker::Hit(SHit* pHDS)
{
    //хит может меняться в зависимости от ранга (новички получают больше хита, чем ветераны)
    SHit HDS = *pHDS;
    npc_fists::block(*this, HDS);
    HDS.add_wound = true;

    // Plugin API: npc_on_before_hit - the subscribers may change the power of the hit or cancel it. Not for an
    // invulnerable stalker: CCustomMonster::Hit drops its hits anyway (as CBaseMonster::Hit does before its event)
    bool hit_cancelled = false;
    if (g_Alive() && !invulnerable())
    {
        PERF_SCOPE(hit_bus_before); // 30-game-events.md
        hit_cancelled = !gw::addons::character::BeforeHit(this, HDS, false);
    }
    if (hit_cancelled)
    {
        npc_fists::cancel_contact(pHDS);
        return;
    }

    //AVO: get bone names from IDs
    //if (HDS.whoID == 0) // if shot by actor
    //{
    //    pcstr bone_name = smart_cast<IKinematics*>(Visual())->LL_BoneName_dbg(HDS.boneID);
    //    Msg("Bone [%d]->[%s]", HDS.boneID, bone_name);
    //}
    //-AVO

    float hit_power = HDS.power * m_fRankImmunity;

    if (m_boneHitProtection && HDS.hit_type == ALife::eHitTypeFireWound)
    {
        const float BoneArmor = m_boneHitProtection->getBoneArmor(HDS.bone());

        if (wounded()) // уже лежит => добивание
        {
            hit_power = 1000.f;
        }
        else if (m_boneHitProtection->m_hitFracType == SBoneProtections::HitFractionNPC) // COP
        {
            if (!fis_zero(BoneArmor, EPS))
            {
                const float ap = HDS.armor_piercing;

                if (ap > BoneArmor)
                {
                    // Negative armor is valid; ordinary buckshot has zero AP. Never divide by zero.
                    // With no positive penetration use the unarmored incoming power.
                    float d_hit_power = ap > EPS ? (ap - BoneArmor) / ap : 1.f;
                    if (d_hit_power < m_boneHitProtection->m_fHitFrac)
                        d_hit_power = m_boneHitProtection->m_fHitFrac;

                    hit_power *= d_hit_power;
                    VERIFY(hit_power >= 0.0f);
                }
                else
                {
                    hit_power *= m_boneHitProtection->m_fHitFrac;
                    HDS.add_wound = false;
                }
            }
        }
        else if (GMLib.GetLibraryVersion() >= GAMEMTL_VERSION_CS)
        {
            const float ap = HDS.armor_piercing;

            if (ap > EPS && ap > BoneArmor)
            {
                const float d_ap = ap - BoneArmor;
                hit_power *= (d_ap / ap);

                if (hit_power < m_boneHitProtection->m_fHitFrac)
                    hit_power = m_boneHitProtection->m_fHitFrac;

                if (hit_power < 0.0f)
                    hit_power = 0.0f;
            }
            else
            {
                hit_power *= m_boneHitProtection->m_fHitFrac;
                HDS.add_wound = false;
            }
        }
        else if (GMLib.GetLibraryVersion() == GAMEMTL_VERSION_SOC)
        {
            const float NewHitPower = HDS.damage() - BoneArmor;

            if (NewHitPower < HDS.power * m_boneHitProtection->m_fHitFrac)
                hit_power = HDS.power * m_boneHitProtection->m_fHitFrac;
            else
                hit_power = NewHitPower;
        }
    }
    HDS.power = hit_power;

    if (g_Alive())
    {
        bool already_critically_wounded = critically_wounded();

        if (!already_critically_wounded)
        {
            CMemberOrder* member_order = agent_manager().member().get_member(ID());
            const CCoverPoint* cover = member_order ? member_order->cover() : 0;
            if (!invulnerable() && cover && HDS.initiator() && (HDS.initiator()->ID() != ID()) &&
                !fis_zero(HDS.damage()) && brain().affect_cover())
            {
                agent_manager().location().add(
                    xr_new<CDangerCoverLocation>(cover, Device.dwTimeGlobal, DANGER_INTERVAL, DANGER_DISTANCE));
            }
        }

        const CEntityAlive* entity_alive = smart_cast<const CEntityAlive*>(HDS.initiator());
        if (entity_alive && !wounded())
        {
            if (is_relation_enemy(entity_alive))
                sound().play(eStalkerSoundInjuring);
            //			else
            //				sound().play		(eStalkerSoundInjuringByFriend);
        }

//        int weapon_type = -1;
//        if (best_weapon())
//            weapon_type = best_weapon()->object().ef_weapon_type();

        if (!wounded() && !already_critically_wounded)
        {
            bool became_critically_wounded = update_critical_wounded(HDS.boneID, HDS.power);
            if (!became_critically_wounded && animation().script_animations().empty() && (HDS.bone() != BI_NONE))
            {
                Fvector D;
                float yaw, pitch;
                D.getHP(yaw, pitch);

#pragma todo("Dima to Dima : forward-back bone impulse direction has been determined incorrectly!")
                float power_factor = m_power_fx_factor * HDS.damage() / 100.f;
                clamp(power_factor, 0.f, 1.f);

                // IKinematicsAnimated		*tpKinematics = smart_cast<IKinematicsAnimated*>(Visual());
#ifdef DEBUG
                IKinematics* tpKinematics = smart_cast<IKinematics*>(Visual());
                tpKinematics->LL_GetBoneInstance(HDS.bone());
                if (HDS.bone() >= tpKinematics->LL_BoneCount())
                {
                    Msg("tpKinematics has no bone_id %d", HDS.bone());
                    HDS._dump();
                }
#endif
                //				int						fx_index =
                //iFloor(tpKinematics->LL_GetBoneInstance(HDS.bone()).get_param(1)
                //+
                //(angle_difference(movement().m_body.current.yaw,-yaw) <= PI_DIV_2 ? 0 : 1));
                //				if (fx_index != -1)
                //					animation().play_fx	(power_factor,fx_index);
            }
            else
            {
                if (!already_critically_wounded && became_critically_wounded)
                {
                    if (HDS.who)
                    {
                        CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(HDS.who);
                        if (stalker && stalker->g_Alive())
                            stalker->on_critical_wound_initiator(this);
                    }
                }
            }
        }
    }

    if (g_Alive() && (!m_hit_callback || m_hit_callback(&HDS)))
    {
        float const damage_factor = invulnerable() ? 0.f : 100.f;
        memory().hit().add(damage_factor * HDS.damage(), HDS.direction(), HDS.who, HDS.boneID);
    }

    // conditions().health()			= 1.f;

    inherited::Hit(&HDS);
}

void CAI_Stalker::HitSignal(float amount, Fvector& vLocalDir, IGameObject* who, s16 element) {}
void CAI_Stalker::OnItemTake(CInventoryItem* inventory_item)
{
    CObjectHandler::OnItemTake(inventory_item);
    m_item_actuality = false;
    m_sell_info_actuality = false;
}

void CAI_Stalker::OnItemDrop(CInventoryItem* inventory_item, bool just_before_destroy)
{
    CObjectHandler::OnItemDrop(inventory_item, just_before_destroy);

    m_item_actuality = false;
    m_sell_info_actuality = false;

    if (inventory_item == m_best_item_to_kill)
        m_best_item_to_kill = nullptr;
    if (inventory_item == m_best_ammo)
        m_best_ammo = nullptr;
    if (inventory_item == m_best_found_item_to_kill)
        m_best_found_item_to_kill = nullptr;
    if (inventory_item == m_best_found_ammo)
        m_best_found_ammo = nullptr;

    if (!g_Alive())
        return;

    if (!critically_wounded())
        return;

    //	VERIFY						(inventory().ActiveItem());

    if (inventory().ActiveItem() && (inventory().ActiveItem() != inventory_item))
        return;

    brain().CStalkerPlanner::m_storage.set_property(StalkerDecisionSpace::eWorldPropertyCriticallyWounded, false);
}

void CAI_Stalker::update_best_item_info()
{
    if (m_bTrading || !m_can_select_weapon)
        return;

    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerBestItemUpdate); // 45-engine-ai-audit.md, F11
    update_best_item_info_impl();
}

namespace
{
// plans/addon_companion_extended/npc_equipment.md: an equipment_editable NPC never moves a slot item to the ruck to
// show another one (CObjectActionShow, show_slot in object_actions.cpp): an item of its ruck can be taken in hands only
// when there is a free slot for it - its base slot or, for a weapon of the slots 2 / 3, the other one of them (the
// other slots: as before)
bool equipment_slot_free_for(const CInventory& inv, const CInventoryItem* item)
{
    const u16 base = item->BaseSlot();
    if (base == NO_ACTIVE_SLOT || !inv.ItemFromSlot(base))
        return true;
    if (base == INV_SLOT_2 || base == INV_SLOT_3)
        return !inv.ItemFromSlot(base == INV_SLOT_2 ? INV_SLOT_3 : INV_SLOT_2);
    return true; // the other slots (grenades...): CObjectActionShow replaces what lies there, as before
}
} // namespace

void CAI_Stalker::update_best_item_info_impl()
{
    if (m_best_item_to_kill)
    {
        bool still_in_inventory = false;
        for (TIItemContainer::iterator it = inventory().m_all.begin(); it != inventory().m_all.end(); ++it)
        {
            if (*it == m_best_item_to_kill)
            {
                still_in_inventory = true;
                break;
            }
        }
        if (!still_in_inventory)
        {
            m_best_item_to_kill = nullptr;
            m_best_ammo = nullptr;
        }
    }

    luabind::functor<CScriptGameObject*> funct;
    bool has_update_best_weapon;
    {
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerBestItemLuaLookup); // F11
        has_update_best_weapon = GEnv.ScriptEngine->functor("ai_stalker.update_best_weapon", funct);
    }
    if (has_update_best_weapon)
    {
        CScriptGameObject* GO = nullptr;
        CGameObject* game_object = m_best_item_to_kill ? &m_best_item_to_kill->object() : nullptr;
        bool const can_query_section = m_best_item_to_kill && m_best_item_to_kill->m_pInventory && game_object &&
            !game_object->getDestroy() && Level().Objects.net_Find(game_object->ID()) == game_object;
        if (can_query_section && game_object->NameSection && pSettings->section_exist(game_object->NameSection))
        {
            CWeapon* cur_itm = smart_cast<CWeapon*>(m_best_item_to_kill);
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerBestItemLuaCall); // F11
            GO = funct(lua_game_object(), cur_itm ? cur_itm->lua_game_object() : nullptr);
        }

        CInventoryItem* bw = GO ? smart_cast<CInventoryItem*>(&GO->object()): nullptr;
        if (bw)
        {
            m_best_item_to_kill = bw;
            m_best_ammo = bw;
            return;
        }
    }

    ai().ef_storage().alife_evaluation(false);
    /* Alundaio: This is what causes stalkers to switch weapons during combat; It's stupid
    if (m_item_actuality && m_best_item_to_kill && m_best_item_to_kill->can_kill())
    {
        if (!memory().enemy().selected())
            return;

        ai().ef_storage().non_alife().member() = this;
        ai().ef_storage().non_alife().enemy() = memory().enemy().selected() ? memory().enemy().selected() : this;
        ai().ef_storage().non_alife().member_item() = &m_best_item_to_kill->object();
        float value;
        value = ai().ef_storage().m_pfWeaponEffectiveness->ffGetValue();
        if (fsimilar(value, m_best_item_value))
            return;
    }
    */

    const bool editable = equipment_editable();

    // initialize parameters
    m_item_actuality = true;
    ai().ef_storage().non_alife().member() = this;
    ai().ef_storage().non_alife().enemy() = memory().enemy().selected() ? memory().enemy().selected() : this;
    m_best_item_to_kill = 0;
    m_best_ammo = 0;
    m_best_found_item_to_kill = 0;
    m_best_found_ammo = 0;
    m_best_item_value = 0.f;

    // try to find the best item which can kill
    // plans/addon_companion_extended/npc_equipment.md: an NPC whose equipment the player sets up (equipment_editable)
    // fights with the weapons of its slots 2 / 3 first - what the player gave it is not swapped for a "better" one of
    // the ruck. A weapon of these slots is ready even without ammo in the inventory while the NPC shoots without ammo
    // (EquipmentSlotWeaponReady: unlimited_ammo, as every live stalker), so the whole inventory (the knife too) is
    // looked at only when no weapon is there or its ammo cannot be unlimited; of the ruck - only an item with a free slot
    // (equipment_slot_free_for): the slots the player filled stay as they are
    for (int pass = editable ? 0 : 1; pass < 2 && !m_best_item_to_kill; ++pass)
    {
        TIItemContainer::iterator I = inventory().m_all.begin();
        TIItemContainer::iterator E = inventory().m_all.end();
        for (; I != E; ++I)
        {
            const bool in_slot = inventory().InSlot(*I);
            if (pass == 0 && !(in_slot && ((*I)->CurrSlot() == INV_SLOT_2 || (*I)->CurrSlot() == INV_SLOT_3)))
                continue;
            if (pass == 1 && editable && !in_slot && !equipment_slot_free_for(inventory(), *I))
                continue;
            if ((*I)->can_kill() || (pass == 0 && EquipmentSlotWeaponReady(*I)))
            {
                ai().ef_storage().non_alife().member_item() = &(*I)->object();
                float value;
                if (memory().enemy().selected())
                    value = ai().ef_storage().m_pfWeaponEffectiveness->ffGetValue();
                else
                    value = (float)(*I)->Cost();

                if (!fsimilar(value, m_best_item_value) && (value < m_best_item_value))
                    continue;

                if (!fsimilar(value, m_best_item_value) && (value > m_best_item_value))
                {
                    m_best_item_value = value;
                    m_best_item_to_kill = *I;
                    continue;
                }

                VERIFY(fsimilar(value, m_best_item_value));
                if (m_best_item_to_kill && ((*I)->Cost() <= m_best_item_to_kill->Cost()))
                    continue;

                m_best_item_value = value;
                m_best_item_to_kill = *I;
            }
        }
    }

    // check if we found
    if (m_best_item_to_kill)
    {
        m_best_ammo = m_best_item_to_kill;
        return;
    }

    // so we do not have such an item
    // check if we remember we saw item which can kill
    // or items which can make my item killing
    {
        xr_vector<const CGameObject*>::const_iterator I = memory().item().objects().begin();
        xr_vector<const CGameObject*>::const_iterator E = memory().item().objects().end();
        for (; I != E; ++I)
        {
            const CInventoryItem* inventory_item = smart_cast<const CInventoryItem*>(*I);
            if (!inventory_item || !memory().item().useful(&inventory_item->object()))
                continue;
            CInventoryItem* item = inventory_item->can_kill(&inventory());
            if (item)
            {
                ai().ef_storage().non_alife().member_item() = &inventory_item->object();
                float value = ai().ef_storage().m_pfWeaponEffectiveness->ffGetValue();
                if (value > m_best_item_value)
                {
                    m_best_item_value = value;
                    m_best_found_item_to_kill = inventory_item;
                    m_best_found_ammo = 0;
                    m_best_ammo = item;
                }
            }
            else
            {
                item = inventory_item->can_make_killing(&inventory());
                if (!item)
                    continue;

                ai().ef_storage().non_alife().member_item() = &item->object();
                float value = ai().ef_storage().m_pfWeaponEffectiveness->ffGetValue();
                if (value > m_best_item_value)
                {
                    m_best_item_value = value;
                    m_best_item_to_kill = item;
                    m_best_found_item_to_kill = 0;
                    m_best_found_ammo = inventory_item;
                }
            }
        }
    }

    // check if we found such an item
    if (m_best_found_item_to_kill || m_best_found_ammo)
        return;

    // check if we remember we saw item to kill
    // and item which can make this item killing
    xr_vector<const CGameObject*>::const_iterator I = memory().item().objects().begin();
    xr_vector<const CGameObject*>::const_iterator E = memory().item().objects().end();
    for (; I != E; ++I)
    {
        const CInventoryItem* inventory_item = smart_cast<const CInventoryItem*>(*I);
        if (!inventory_item || !memory().item().useful(&inventory_item->object()))
            continue;
        const CInventoryItem* item = inventory_item->can_kill(memory().item().objects());
        if (item)
        {
            ai().ef_storage().non_alife().member_item() = &inventory_item->object();
            float value = ai().ef_storage().m_pfWeaponEffectiveness->ffGetValue();
            if (value > m_best_item_value)
            {
                m_best_item_value = value;
                m_best_found_item_to_kill = inventory_item;
                m_best_found_ammo = item;
            }
        }
    }
}

bool CAI_Stalker::item_to_kill()
{
    update_best_item_info();
    return (!!m_best_item_to_kill);
}

bool CAI_Stalker::item_can_kill()
{
    update_best_item_info();
    return (!!m_best_ammo);
}

bool CAI_Stalker::remember_item_to_kill()
{
    update_best_item_info();
    return (!!m_best_found_item_to_kill);
}

bool CAI_Stalker::remember_ammo()
{
    update_best_item_info();
    return (!!m_best_found_ammo);
}

bool CAI_Stalker::ready_to_kill()
{
    return (m_best_item_to_kill && inventory().ActiveItem() &&
        (inventory().ActiveItem()->object().ID() == m_best_item_to_kill->object().ID()) &&
        m_best_item_to_kill->ready_to_kill());
}

bool CAI_Stalker::ready_to_detour()
{
    if (!ready_to_kill())
        return (false);

    CWeapon* weapon = smart_cast<CWeapon*>(m_best_item_to_kill);
    if (!weapon)
        return (false);

    return (weapon->GetAmmoElapsed() > weapon->GetAmmoMagSize() / 2);
}

namespace detail::stalker::fire
{
class ray_query_param
{
public:
    CAI_Stalker* m_holder;
    float m_power;
    float m_power_threshold;
    bool m_can_kill_enemy;
    bool m_can_kill_member;
    float m_pick_distance;

public:
    IC ray_query_param(const CAI_Stalker* holder, float power_threshold, float distance)
    {
        m_holder = const_cast<CAI_Stalker*>(holder);
        m_power_threshold = power_threshold;
        m_power = 1.f;
        m_can_kill_enemy = false;
        m_can_kill_member = false;
        m_pick_distance = distance;
    }
};

IC bool ray_query_callback(collide::rq_result& result, LPVOID params)
{
    ray_query_param* param = (ray_query_param*)params;

    if (result.O)
    {
        CEntityAlive* entity_alive = smart_cast<CEntityAlive*>(result.O);
        if (entity_alive)
        {
            if (!entity_alive->g_Alive())
                return (true);
            if (result.range < param->m_pick_distance)
                param->m_pick_distance = result.range;
            if (param->m_holder->is_relation_enemy(entity_alive) &&
                (entity_alive != Actor() || param->m_holder->memory().enemy().selected() == entity_alive))
            {
                param->m_can_kill_enemy = true;
                return (true);
            }
            param->m_can_kill_member = true;
            return (false);
        }
    }

    const SGameMtl* mtl = nullptr;
    if (!result.O)
    {
        const CDB::MODEL* model = Level().ObjectSpace.GetStaticModel();
        const CDB::TRI* tris = Level().ObjectSpace.GetStaticTris();
        const u32 count = model ? model->get_tris_count() : 0u;
        if (tris && result.element >= 0 && static_cast<u32>(result.element) < count)
            mtl = GMLib.GetMaterialByIdx(tris[result.element].material);
    }
    else if (IKinematics* V = smart_cast<IKinematics*>(result.O->Visual()))
    {
        if (result.element >= 0 && static_cast<u32>(result.element) < V->LL_BoneCount())
        {
            const CBoneData& B = V->LL_GetData(static_cast<u16>(result.element));
            mtl = GMLib.GetMaterialByIdx(B.game_mtl_idx);
        }
    }

    static_assert(game_mtl_ray::kFlagPassable == SGameMtl::flPassable, "GameMtlRayFilter passable bit mismatch");
    static_assert(game_mtl_ray::kFlagLiquid == SGameMtl::flLiquid, "GameMtlRayFilter liquid bit mismatch");

    // Bullet-passable surfaces (reeds/bushes, wire fence, water, fake) do not stop bullets and must not stop
    // firing/friendly-fire rays: otherwise allies behind reeds are missed by m_can_kill_member and enemies behind
    // shootable foliage falsely fail m_can_kill_enemy / pick_distance.
    if (mtl && game_mtl_ray::is_bullet_passable(mtl->Flags.get(), mtl->fShootFactor))
        return (true);

    float power = param->m_holder->feel_vision_mtl_transp(result.O, result.element);
    param->m_power *= power;

    if (param->m_power > param->m_power_threshold)
        return (true);

    if (result.range < param->m_pick_distance)
        param->m_pick_distance = result.range;
    return (false);
}
} // namespace detail::stalker::fire

// 22-game-thread.md, step 1b (plans/optimization_mt): the fast friendly-fire pick. update_can_kill_info casts up to
// 5 rays from the muzzle (CAI_Stalker::can_kill_entity_from: the aim direction and 4 side rays a safety angle off
// it). Each ray decides by the first thing it meets in distance order (ray_query_callback): a living creature stops
// it (an enemy -> m_can_kill_enemy, anybody else - a friend, a neutral, the actor, a corpse -> m_can_kill_member),
// the level geometry and other objects let it through while their vision transparency keeps the power above the
// threshold.
// The original pick made every ray a full ObjectSpace.RayQuery - a q_ray through the spatial tree, then the precise
// (bone-level) test of EVERY collidable object whose bounding sphere the ray crosses (~47 a ray in a crowd fight), the
// hits sorted and handed to the callback up to the first stop: everything behind the first stop was tested for
// nothing. The fast pick gives the same answer, cheaper:
// - one q_frustum around the cone that holds all 5 rays instead of a q_ray per ray (stalker_ff_gather);
// - per ray: the sorted level hits through the first opaque surface, the candidates the ray crosses (the very sphere
//   test q_ray does), ordered by where the ray enters their sphere, and the precise test of a candidate only when the
//   walk gets to it, so nothing behind the first stop is tested (stalker_ff_ray).
// The hits reach ray_query_callback in the same order as with RayQuery, so m_can_kill_member, m_can_kill_enemy and
// m_pick_distance come out the same, the friendly actor and allies behind a wall included (2026-10-15: a shadow run of
// both picks in a crowd fight found no difference).
//
// 24-critical-path.md, G2 (always on since 2026-10-16; heavy fight: ~37 picks a frame, 97 us each, ~100 precise
// skeleton tests a pick):
// - G2a, the pick cache: any stalker - seen or not - keeps its real pick for up to npc_ff_pick_cache_ms and
//   npc_ff_pick_cache_frames frames while the selected enemy and the item in the hands are the same, the muzzle moved
//   less than 0.5 m and the aim turned less than the safety angle of the side rays (so the new fan of rays stays
//   within the old one). Never when the enemy is the actor, the stalker is the view entity, or the actor is within
//   npc_ff_pick_cache_actor_dist m of the line of fire. A friend stepping into the line is noticed up to that much
//   later (as with the unseen-stalker LOD of 22-game-thread.md, step 1, which is checked first and is not changed);
//   the object handler and Think already share the pick of the frame (m_pick_frame_id).
// - G2b, the cut: with a selected enemy, the rays see objects only up to the enemy distance +
//   npc_ff_pick_cut_behind m (the gather cone ends there too, so it holds far fewer objects); the level geometry is
//   tested up to the same distance and the pick distance of a clear ray stays the full range. The actor is the
//   exception: a ray that crosses the actor's sphere behind the cut keeps its full length (geometry and the actor).
//   What changes: a side ray that misses the enemy no longer stops at a friend (or another enemy) far behind it.
//   The coarse sphere test before the bone shapes is CCF_Skeleton::_RayQuery's own (bv_sphere before BuildState).
// The tunables, saved (console_commands.cpp, CCC_Integer):
int npc_ff_pick_cache_ms = 35; // ms: the oldest real pick the cache hands out
int npc_ff_pick_cache_frames = 2; // the most frames in a row served from the cache
int npc_ff_pick_cache_actor_dist = 4; // m: the actor nearer to the line of fire -> a real pick
int npc_ff_pick_cut_behind = 5; // m: how far behind the enemy the rays still see objects

namespace
{
// The safety angle of CAI_Stalker::can_kill_entity_from (its local safety_fire_angle): every side ray is this far
// from the aim direction or nearer
constexpr float stalker_ff_side_angle = PI_DIV_8 * .125f;
// The candidate cone: wider than the side rays, its apex behind the muzzle and its far end past the ray range, so it
// holds every bounding sphere one of the rays may cross
constexpr float stalker_ff_cone_angle = stalker_ff_side_angle * 1.5f;
constexpr float stalker_ff_apex_back = 1.5f;
constexpr float stalker_ff_far_margin = 1.f;
// A precise hit may lie a little outside the object's bounding sphere (a bone shape vs the spatial sphere): an object
// is tested this much before the ray enters its sphere, so its hits are still handed over in distance order
constexpr float stalker_ff_order_margin = .5f;

struct stalker_ff_candidate
{
    ICollisionForm* cform;
    Fsphere sphere; // the spatial sphere, the one q_ray tests
    IGameObject* object;
};

struct stalker_ff_entry
{
    float t; // the distance along the ray at which the precise test is due
    u32 index; // into stalker_ff_context::candidates
};

// The buffers of the pick in progress (thread_local like the buffers of CObjectSpace)
void sort_ff_entries(xr_vector<stalker_ff_entry>& entries)
{
    std::sort(entries.begin(), entries.end(),
        [](const stalker_ff_entry& a, const stalker_ff_entry& b) { return a.t < b.t; });
}

struct ObjectHandlerRay
{
    Fvector direction;
    float range;
    u32 skipped;
    xr_vector<stalker_ff_entry> entries;
};

struct ObjectHandlerBatch
{
    Fvector start;
    float distance, limit;
    u32 actor;
    static constexpr u32 RayCount = 4;
    ObjectHandlerRay rays[RayCount];

    // Low bits reserve individual rays. High bits publish the worker's completed vectors.
    static constexpr u32 AllRays = (1u << RayCount) - 1;
    std::atomic<u32> progress{0};
    u32 workerRays{};
    bool split{};
    unsigned fpControl{};
    size_t executor{};

    bool fpCompatible{};

    // Keep the original iteration order, including ties in the final sort.
    NO_INLINE static void gather(const xr_vector<stalker_ff_candidate>& candidates, const Fvector& origin,
        const Fvector& dir, float distance, float range, xr_vector<stalker_ff_entry>& entries, u32& skipped)
    {
        const auto count = candidates.size();
        entries.clear();
        for (u32 i = 0; i < count; ++i)
        {
            int quantity;
            float t[2];
            const auto result = candidates[i].sphere.intersect(origin, dir, distance, quantity, t);
            if (result == Fsphere::rpOriginInside)
                entries.push_back({ 0.f, i });
            else if (result == Fsphere::rpOriginOutside && t[0] < distance)
            {
                if (t[0] >= range)
                    ++skipped;
                else
                    entries.push_back({ _max(0.f, t[0] - stalker_ff_order_margin), i });
            }
        }
        sort_ff_entries(entries);
    }

#if defined(XR_ARCHITECTURE_X64)
    void compute(const xr_vector<stalker_ff_candidate>& candidates)
    {
        ZoneScopedN("ObjectHandlerBatch/worker");
        executor = TaskManager::GetCurrentWorkerID();
        fpCompatible = (_mm_getcsr() & 0xffc0u) == fpControl;
        if (!fpCompatible)
            return;
        for (u32 index = 0; index < RayCount; ++index)
        {
            const u32 bit = 1u << index;
            if (split)
            {
                const u32 previous = progress.fetch_or(bit, std::memory_order_relaxed);
                if ((previous & AllRays) == AllRays)
                    break;
                if (previous & bit)
                    continue;
            }
            auto& ray = rays[index];
            ray.range = limit;
            ray.skipped = 0;
            int count;
            float t[2];
            if (actor < candidates.size() && limit < distance &&
                candidates[actor].sphere.intersect(start, ray.direction, distance, count, t) == Fsphere::rpOriginOutside &&
                t[0] < distance && t[0] >= limit)
                ray.range = distance;

            gather(candidates, start, ray.direction, distance, ray.range, ray.entries, ray.skipped);
            ++workerRays;
            if (split)
                progress.fetch_or(bit << RayCount, std::memory_order_release);
        }
    }
#endif
};

struct ObjectHandlerStats
{
    u32 batches{}, remote{}, used{}, rejected{}, errors{};
    u32 remoteRays{}, localRays{}, published{}, contested{};
    double waitUs{};
};
thread_local ObjectHandlerStats ohStats;

// The candidate vector belongs to this pick. Drain the task before any exit can recycle it.
struct ObjectHandlerJoin
{
    ObjectHandlerBatch& batch;
    Task* task{};
    bool joined{};

    void wait()
    {
        if (!task || joined)
            return;
        ZoneScopedN("ObjectHandlerBatch/wait");
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        TaskScheduler->Wait(*task);
        // Task::IsFinished reads the release-decremented job count with relaxed ordering.
        std::atomic_thread_fence(std::memory_order_acquire);
        ohStats.waitUs += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        joined = true;
        ++ohStats.batches;
        const bool remote = batch.executor != TaskManager::GetCurrentWorkerID();
        ohStats.remote += remote;
        ohStats.remoteRays += remote ? batch.workerRays : 0;
        ohStats.rejected += !batch.fpCompatible;
    }

    ObjectHandlerRay* take(u32 index)
    {
        if (!task)
            return nullptr;
        if (!joined)
        {
            const u32 bit = 1u << index;
            const u32 previous = batch.progress.fetch_or(bit, std::memory_order_acquire);
            if (!(previous & bit))
            {
                ++ohStats.localRays;
                return nullptr;
            }
            if (previous & (bit << ObjectHandlerBatch::RayCount))
                ++ohStats.published;
            else
            {
                // Both threads advance in order. All later rays now belong to the worker.
                ++ohStats.contested;
                wait();
            }
        }
        if (!batch.fpCompatible)
            return nullptr;
#if defined(XR_ARCHITECTURE_X64)
        if ((_mm_getcsr() & 0xffc0u) != batch.fpControl)
        {
            ++ohStats.rejected;
            return nullptr;
        }
#endif
        return &batch.rays[index];
    }

    ~ObjectHandlerJoin()
    {
        if (task && !joined)
        {
            batch.progress.fetch_or(ObjectHandlerBatch::AllRays, std::memory_order_relaxed);
            wait();
        }
    }
};

#if XR_PERF_METRICS
struct FirePickStats
{
    u32 picks{}, rays{}, precise{}, preciseHits{};
    u64 total{}, gather{}, statics{}, order{}, exact{};
};
thread_local FirePickStats firePickStats;
thread_local FirePickStats* firePickSample{};

struct FirePickPhase
{
    u64* ticks{};
    u64 start{};

    explicit FirePickPhase(u64 FirePickStats::*phase)
    {
        if (firePickSample)
        {
            ticks = &(firePickSample->*phase);
            start = xray::perf::Ticks();
        }
    }

    ~FirePickPhase()
    {
        if (ticks)
            *ticks += xray::perf::Ticks() - start;
    }
};

struct FirePickSampleScope
{
    FirePickStats* previous = firePickSample;
    u64 start{};

    FirePickSampleScope()
    {
        static const bool enabled = strstr(Core.Params, "-ff_profile") != nullptr;
        thread_local u32 count{};
        firePickSample = nullptr;
        if (enabled && xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler &&
            (++count & 15u) == 0)
        {
            firePickSample = &firePickStats;
            start = xray::perf::Ticks();
        }
    }

    ~FirePickSampleScope()
    {
        if (firePickSample)
        {
            auto& stats = *firePickSample;
            stats.total += xray::perf::Ticks() - start;
            if (++stats.picks == 256)
            {
                const auto ms = [](u64 ticks) { return xray::perf::TicksToMilliseconds(ticks); };
                Msg("* [ff_profile] picks=%u rays=%u precise=%u hits=%u total_ms=%.3f gather_ms=%.3f "
                    "static_ms=%.3f order_ms=%.3f exact_ms=%.3f",
                    stats.picks, stats.rays, stats.precise, stats.preciseHits, ms(stats.total), ms(stats.gather),
                    ms(stats.statics), ms(stats.order), ms(stats.exact));
                stats = {};
            }
        }
        firePickSample = previous;
    }
};
#endif

struct stalker_ff_context
{
    xr_vector<ISpatial*> spatial;
    xr_vector<stalker_ff_candidate> candidates;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    xr_vector<ISpatial*> referenceSpatial;
    xr_vector<stalker_ff_candidate> snapshotCandidates;
#endif
    ObjectHandlerBatch batch;
    ObjectHandlerRay* prepared{};
    bool shadow{};
    xr_vector<stalker_ff_entry> entries;
    collide::rq_results object_hits; // the hits of one precise test
    xr_vector<collide::rq_result> pending; // precise hits not handed over yet
    // 24-critical-path.md, G2b: the enemy distance + npc_ff_pick_cut_behind along the ray (flt_max without an enemy),
    // whether the rays stop seeing objects there (the cut is nearer than the ray range), and the actor among the
    // candidates (u32(-1) = not there)
    float cut{flt_max};
    bool apply_cut{false};
    u32 actor_index{u32(-1)};
};

thread_local stalker_ff_context stalker_ff;

static CFrustum make_fire_cone(const Fvector& position, const Fvector& direction, float distance, float cut)
{
    Fvector axis = direction;
    const float length = axis.magnitude();
    axis.normalize_safe();
    Fvector helper;
    if (_abs(axis.y) < .99f)
        helper.set(0.f, 1.f, 0.f);
    else
        helper.set(1.f, 0.f, 0.f);
    Fvector right, up;
    right.crossproduct(helper, axis).normalize();
    up.crossproduct(axis, right);

    Fvector apex;
    apex.mad(position, axis, -stalker_ff_apex_back);
    const float cos_a = _cos(stalker_ff_cone_angle);
    const float sin_a = _sin(stalker_ff_cone_angle);

    // CFrustum keeps what lies on the negative side of its planes: the normals look out of the cone. The 4 side
    // planes go through the apex; the far one is past the end of the longest ray
    CFrustum frustum;
    frustum._clear();
    Fplane plane;
    Fvector normal;
    normal.mul(right, cos_a).mad(axis, -sin_a);
    frustum._add(plane.build(apex, normal));
    normal.mul(right, -cos_a).mad(axis, -sin_a);
    frustum._add(plane.build(apex, normal));
    normal.mul(up, cos_a).mad(axis, -sin_a);
    frustum._add(plane.build(apex, normal));
    normal.mul(up, -cos_a).mad(axis, -sin_a);
    frustum._add(plane.build(apex, normal));
    Fvector far_point;
    const float far_distance = cut < distance ? cut : distance * _max(1.f, length);
    far_point.mad(apex, axis, stalker_ff_apex_back + far_distance + stalker_ff_far_margin);
    frustum._add(plane.build(far_point, axis));
    return frustum;
}

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
namespace
{
// Capture only objects reached by the normal central ray. The side rays use the same
// candidate indices, so a lookup never needs to scan the candidate list or issue a second query.
class SideExactPick
{
    static constexpr u32 InitialForms = 4;
    static constexpr u32 MaxForms = 24;
    static constexpr u32 Sides = 4;
    struct Shape
    {
        CCF_Skeleton* form{};
        CCF_Skeleton::RaySnapshot input;
        xr_vector<CCF_Skeleton::RayHit> hits[Sides];
        std::atomic<u32> ready{0};
    };
    struct Stats
    {
        u32 picks{}, attempts{}, captured{}, tasks{}, remote{}, computed{}, queries{}, unavailable{}, used{}, hits{};
        u32 extended{}, stale{}, rejected{}, errors{};
        double waitUs{};
    };
    struct Buffer
    {
        Shape shapes[MaxForms];
        xr_vector<u8> slots;
        Stats stats;
    };

    static Buffer& storage()
    {
        thread_local Buffer buffer;
        return buffer;
    }

    Buffer& buffer = storage();
    Stats& stats = buffer.stats;
    Fvector start, directions[Sides];
    float distance;
    unsigned fp;
    size_t producer;
    u32 count{}, computed{};
    Task* task{};
    std::atomic<u32> published{0};
    std::atomic<bool> accepting{false}, closing{false};
    bool remote{}, rejected{};
    static bool shadow()
    {
        static const bool value = strstr(Core.Params, "-oh_exact_shadow") != nullptr;
        return value;
    }

    void launch()
    {
        if (task || count < 2)
            return;
        published.store(count, std::memory_order_release);
        ++stats.tasks;
        task = &TaskScheduler->AddTask([this]
        {
            ZoneScopedN("ObjectHandlerExact/worker");
            if (closing.load(std::memory_order_acquire) || producer == TaskManager::GetCurrentWorkerID())
                return;
            if ((_mm_getcsr() & 0xffc0u) != fp)
            {
                rejected = true;
                return;
            }
            remote = true;
            accepting.store(true, std::memory_order_relaxed);
            for (u32 side = 0; side < Sides; ++side)
            {
                const collide::ray_defs ray(start, directions[side], distance, CDB::OPT_CULL, collide::rqtBoth);
                // Each new slot is immutable after publication. Never wait for more input.
                for (u32 i = 0; i < published.load(std::memory_order_acquire); ++i)
                {
                    if (closing.load(std::memory_order_acquire))
                        return;
                    auto& shape = buffer.shapes[i];
                    if (!CCF_Skeleton::RaySnapshotMayHit(shape.input, ray))
                        continue;
                    CCF_Skeleton::IntersectRaySnapshot(shape.input, ray, shape.hits[side]);
                    ++computed;
                    shape.ready.fetch_or(1u << side, std::memory_order_release);
                }
            }
            accepting.store(false, std::memory_order_relaxed);
        });
    }

public:
    static SideExactPick*& current()
    {
        thread_local SideExactPick* active{};
        return active;
    }

    static bool enabled()
    {
        static const bool value = strstr(Core.Params, "-oh_exact") != nullptr;
        return value;
    }

    SideExactPick(const Fvector& position, const Fvector& direction, float range, size_t candidates)
        : start(position), distance(range), fp(_mm_getcsr() & 0xffc0u), producer(TaskManager::GetCurrentWorkerID())
    {
        buffer.slots.assign(candidates, 0);
        float y, p;
        direction.getHP(y, p);
        const float angle = PI_DIV_8 * .125f;
        directions[0].setHP(y, p - angle);
        directions[1].setHP(y, p + angle);
        directions[2].setHP(y - angle, p);
        directions[3].setHP(y + angle, p);
        current() = this;
    }

    void capture(u32 index, ICollisionForm* form, const collide::ray_defs& ray)
    {
        // Avoid copying the tail on picks where no pool worker took the task.
        if (count == MaxForms || (task && !accepting.load(std::memory_order_relaxed)) ||
            index >= buffer.slots.size() || buffer.slots[index])
            return;
        ++stats.attempts;
        auto& shape = buffer.shapes[count];
        auto* skeleton = smart_cast<CCF_Skeleton*>(form);
        if (!skeleton || !skeleton->TryCaptureRay(ray, shape.input))
            return;
        shape.form = skeleton;
        shape.ready.store(0, std::memory_order_relaxed);
        buffer.slots[index] = u8(++count);
        ++stats.captured;
        if (task)
        {
            ++stats.extended;
            published.store(count, std::memory_order_release);
        }
        else if (count == InitialForms)
            launch();
    }

    bool beginSide(size_t rayIndex, const collide::ray_defs& ray)
    {
        if (!rayIndex || rayIndex > Sides)
            return false;
        if (!task)
            launch();
        if (!task)
            return false;
        if (ray.flags == CDB::OPT_CULL && ray.range == distance && (_mm_getcsr() & 0xffc0u) == fp &&
            !memcmp(&ray.start, &start, sizeof(Fvector)) &&
            !memcmp(&ray.dir, &directions[rayIndex - 1], sizeof(Fvector)))
            return true;
        ++stats.rejected;
        return false;
    }

    bool consume(u32 index, ICollisionForm* form, size_t side, const collide::ray_defs& ray,
        collide::rq_results& result)
    {
        ++stats.queries;
        if (index >= buffer.slots.size() || !buffer.slots[index])
            return false;
        auto& shape = buffer.shapes[buffer.slots[index] - 1];
        if (shape.form != form || (_mm_getcsr() & 0xffc0u) != fp ||
            !(shape.ready.load(std::memory_order_acquire) & (1u << side)))
        {
            ++stats.unavailable;
            return false;
        }
        const auto status = shape.form->ConsumeRaySnapshot(shape.input, ray, shape.hits[side], result, shadow());
        if (status == CCF_Skeleton::PreparedRayResult::Stale)
        {
            ++stats.stale;
            return false;
        }
        ++stats.used;
        stats.hits += u32(result.r_count());
        if (status == CCF_Skeleton::PreparedRayResult::Mismatch)
        {
            ++stats.errors;
            Msg("! [oh_exact] mismatch frame=%u candidate=%u side=%u", Device.dwFrame, index, u32(side));
        }
        return true;
    }

    ~SideExactPick()
    {
        current() = nullptr;
        if (task)
        {
            ZoneScopedN("ObjectHandlerExact/join");
            closing.store(true, std::memory_order_release);
            using Clock = std::chrono::steady_clock;
            const auto before = Clock::now();
            TaskScheduler->Wait(*task);
            std::atomic_thread_fence(std::memory_order_acquire);
            stats.waitUs += std::chrono::duration<double, std::micro>(Clock::now() - before).count();
            stats.remote += remote;
            stats.rejected += rejected;
            stats.computed += computed;
        }
        if (++stats.picks == 256 || stats.errors)
        {
            Msg("* [oh_exact] shadow=%d picks=%u attempts=%u captured=%u tasks=%u remote=%u computed=%u "
                "queries=%u unavailable=%u used=%u hits=%u stale=%u rejected=%u errors=%u wait_us=%.2f extended=%u",
                int(shadow()), stats.picks, stats.attempts, stats.captured, stats.tasks, stats.remote, stats.computed,
                stats.queries, stats.unavailable, stats.used, stats.hits, stats.stale, stats.rejected, stats.errors, stats.waitUs, stats.extended);
            stats = {};
        }
    }
};

constexpr u32 SkeletonRaySerialPrefix = 16;
constexpr u32 SkeletonRayLookahead = 64;
constexpr size_t MaxPreparedSkeletons = 12;

struct SkeletonRayStats
{
    u32 tried{}, scanned{}, captured{}, batches{}, jobs{}, remote{}, produced{}, remoteWork{}, consumed{}, stale{},
        unfinished{}, unused{}, hits{}, errors{};
    u32 copies{}, reused{}, reusedConsumed{}, reusedHits{}, cachedMisses{}, invalidated{};
    u32 throttled{}, localBatches{}, remoteAfterClose{}, fpRejected{}, lateResults{}, unvisitedResults{};
    double captureUs{}, waitUs{}, cacheSetupUs{};
};
thread_local SkeletonRayStats skeletonRayStats;

class PreparedSkeletonRay
{
    static constexpr u16 InvalidSnapshot = u16(-1);
    static constexpr size_t MaxSnapshotsPerPick = 5 * MaxPreparedSkeletons;

    struct CachedForm
    {
        CCF_Skeleton* form{};
        CCF_Skeleton::RaySnapshot snapshot;
    };

    struct Job
    {
        const CachedForm* shape{};
        u32 slot{}, candidateIndex{};
        bool reused{};
        xr_vector<CCF_Skeleton::RayHit> hits;
        std::atomic<bool> ready{false};
        std::atomic<bool> skipped{false};
    };

    // The old engine query decides whether the object is actually reached.
    struct Scratch
    {
        std::array<Job, MaxPreparedSkeletons> jobs;
        std::array<CachedForm, MaxSnapshotsPerPick> shapes;
        xr_vector<u16> index;
        size_t captures{};
        bool busy{};
        bool pickActive{};
        bool cachePick{};
        bool throttle{};
    };

    static Scratch& WorkBuffer()
    {
        thread_local Scratch scratch;
        return scratch;
    }

    Scratch& scratch = WorkBuffer();
    std::array<Job, MaxPreparedSkeletons>& jobs = scratch.jobs;
    const collide::ray_defs& ray;
    Task* task{};
    size_t count{}, cursor{};
    size_t executor{};
    unsigned fpControl{};
    u32 produced{};
    std::atomic<bool> closed{false};
    bool fpCompatible{};
    bool startedInTime{};
    bool shadow{};
    using Clock = std::chrono::steady_clock;

public:
    static bool Shadow()
    {
        static const bool shadow = strstr(Core.Params, "-skeleton_ray_shadow") != nullptr;
        return shadow;
    }

    static bool Enabled()
    {
        static const bool enabled = Shadow() || strstr(Core.Params, "-skeleton_ray_batch") != nullptr;
        return enabled;
    }

    class PickScope
    {
        Scratch* buffer{};

    public:
        explicit PickScope(size_t candidates)
        {
            static const bool reuse = strstr(Core.Params, "-skeleton_ray_no_reuse") == nullptr;
            if (!Enabled() || !TaskScheduler || candidates < 24 ||
                xray::perf::TlFfCaller() != xray::perf::ff_caller::ObjectHandler)
                return;
            auto& scratch = WorkBuffer();
            if (scratch.pickActive || scratch.busy)
                return;
            buffer = &scratch;
            scratch.pickActive = true;
            scratch.throttle = false;
            scratch.cachePick = reuse;
            if (reuse)
            {
                const auto start = Clock::now();
                scratch.index.assign(candidates, InvalidSnapshot);
                scratch.captures = 0;
                skeletonRayStats.cacheSetupUs +=
                    std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            }
        }

        ~PickScope()
        {
            if (buffer)
            {
                buffer->cachePick = false;
                buffer->pickActive = false;
                buffer->throttle = false;
            }
        }

        PickScope(const PickScope&) = delete;
        PickScope& operator=(const PickScope&) = delete;
    };

    PreparedSkeletonRay(const stalker_ff_context& ctx, const collide::ray_defs& input, bool compare, float firstHit)
        : ray(input), fpControl(_mm_getcsr() & 0xffc0u), shadow(compare)
    {
        ZoneScopedN("SkeletonRayBatch/capture");
        if (scratch.busy)
            return;
        auto& stats = skeletonRayStats;
        ++stats.tried;
        if (scratch.throttle)
        {
            ++stats.throttled;
            return;
        }
        const auto start = Clock::now();
        const u32 limit = _min(SkeletonRayLookahead, static_cast<u32>(ctx.entries.size()));
        if (!scratch.cachePick)
            scratch.captures = 0;
        // Let the game thread run the first part while the worker computes the lookahead.
        for (u32 slot = SkeletonRaySerialPrefix; slot < limit && count < jobs.size(); ++slot)
        {
            const auto& entry = ctx.entries[slot];
            if (entry.t > firstHit)
                break;
            ++stats.scanned;
            const auto cached = scratch.cachePick ? scratch.index[entry.index] : InvalidSnapshot;
            const CachedForm* shape;
            if (cached != InvalidSnapshot)
            {
                shape = &scratch.shapes[cached];
                // A stale miss merely keeps this candidate on the original exact query path.
                if (!CCF_Skeleton::RaySnapshotMayHit(shape->snapshot, ray))
                {
                    ++stats.cachedMisses;
                    continue;
                }
                ++stats.reused;
            }
            else
            {
                if (scratch.captures == scratch.shapes.size())
                    continue;
                auto& captured = scratch.shapes[scratch.captures];
                auto* form = smart_cast<CCF_Skeleton*>(ctx.candidates[entry.index].cform);
                if (!form || !form->TryCaptureRay(ray, captured.snapshot))
                    continue;
                captured.form = form;
                if (scratch.cachePick)
                    scratch.index[entry.index] = static_cast<u16>(scratch.captures);
                ++scratch.captures;
                ++stats.copies;
                shape = &captured;
            }
            auto& job = jobs[count];
            job.shape = shape;
            job.slot = slot;
            job.candidateIndex = entry.index;
            job.reused = cached != InvalidSnapshot;
            job.ready.store(false, std::memory_order_relaxed);
            job.skipped.store(false, std::memory_order_relaxed);
            ++count;
        }
        stats.captured += u32(count);
        stats.captureUs += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        if (count < 2)
        {
            count = 0;
            return;
        }

        task = &TaskScheduler->AddTask([this]
        {
            ZoneScopedN("SkeletonRayBatch/worker");
            executor = TaskManager::GetCurrentWorkerID();
            if (closed.load(std::memory_order_acquire))
                return;
            startedInTime = true;
            fpCompatible = (_mm_getcsr() & 0xffc0u) == fpControl;
            if (!fpCompatible)
                return;
            for (size_t i = 0; i < count && !closed.load(std::memory_order_relaxed); ++i)
            {
                auto& job = jobs[i];
                if (job.skipped.load(std::memory_order_relaxed))
                    continue;
                CCF_Skeleton::IntersectRaySnapshot(job.shape->snapshot, ray, job.hits);
                ++produced;
                job.ready.store(true, std::memory_order_release);
            }
        });
        scratch.busy = true;
        ++stats.batches;
        stats.jobs += u32(count);
    }

    bool consume(u32 slot, ICollisionForm* form, collide::rq_results& result)
    {
        if (cursor >= count || jobs[cursor].slot != slot)
            return false;
        auto& job = jobs[cursor++];
        auto& stats = skeletonRayStats;
        if (!job.ready.load(std::memory_order_acquire))
        {
            job.skipped.store(true, std::memory_order_relaxed);
            ++stats.unfinished;
            return false;
        }
        if (!fpCompatible || (_mm_getcsr() & 0xffc0u) != fpControl || job.shape->form != form)
        {
            ++stats.stale;
            return false;
        }

        const auto outcome = job.shape->form->ConsumeRaySnapshot(job.shape->snapshot, ray, job.hits, result, shadow);
        if (outcome == CCF_Skeleton::PreparedRayResult::Stale)
        {
            if (scratch.cachePick)
            {
                scratch.index[job.candidateIndex] = InvalidSnapshot;
                ++stats.invalidated;
            }
            ++stats.stale;
            return false;
        }
        ++stats.consumed;
        stats.hits += u32(result.r_count());
        if (job.reused)
        {
            ++stats.reusedConsumed;
            stats.reusedHits += u32(result.r_count());
        }
        if (outcome == CCF_Skeleton::PreparedRayResult::Mismatch)
        {
            ++stats.errors;
            Msg("! [skeleton_ray_batch] mismatch at frame=%u slot=%u", Device.dwFrame, slot);
        }
        return true;
    }

    ~PreparedSkeletonRay()
    {
        auto& stats = skeletonRayStats;
        if (task)
        {
            ZoneScopedN("SkeletonRayBatch/join");
            // Once the original walk ends, no speculative result can be consumed.
            closed.store(true, std::memory_order_release);
            const auto start = Clock::now();
            TaskScheduler->Wait(*task);
            stats.waitUs += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            const bool remote = executor != TaskManager::GetCurrentWorkerID();
            stats.remote += remote;
            stats.produced += produced;
            stats.remoteWork += remote ? produced : 0;
            stats.unused += u32(count - cursor);
            stats.localBatches += !remote;
            stats.remoteAfterClose += remote && !startedInTime;
            stats.fpRejected += startedInTime && !fpCompatible;
            for (size_t i = 0; i < count; ++i)
            {
                if (!jobs[i].ready.load(std::memory_order_relaxed))
                    continue;
                stats.lateResults += i < cursor && jobs[i].skipped.load(std::memory_order_relaxed);
                stats.unvisitedResults += i >= cursor;
            }
            // If nobody picked up this ray while its serial walk was running, the next side rays
            // are likely to take the same fallback. Keep the next weapon check eligible to probe.
            static const bool eager = strstr(Core.Params, "-skeleton_ray_eager") != nullptr;
            if (!eager && scratch.pickActive && (!remote || !startedInTime || !fpCompatible))
                scratch.throttle = true;
            scratch.busy = false;
        }
        if (stats.tried >= 512 || stats.errors)
        {
            Msg("* [skeleton_ray_batch] shadow=%d tried=%u scanned=%u captured=%u batches=%u jobs=%u remote=%u "
                "produced=%u remote_work=%u consumed=%u stale=%u unfinished=%u unused=%u hits=%u errors=%u "
                "copies=%u reused=%u reused_consumed=%u reused_hits=%u cached_misses=%u invalidated=%u "
                "throttled=%u local_batches=%u remote_after_close=%u fp_rejected=%u late_results=%u unvisited_results=%u "
                "capture_us=%.1f cache_setup_us=%.1f wait_us=%.1f",
                int(shadow), stats.tried, stats.scanned, stats.captured, stats.batches, stats.jobs, stats.remote,
                stats.produced, stats.remoteWork, stats.consumed, stats.stale, stats.unfinished,
                stats.unused, stats.hits, stats.errors, stats.copies, stats.reused, stats.reusedConsumed,
                stats.reusedHits, stats.cachedMisses, stats.invalidated, stats.throttled, stats.localBatches,
                stats.remoteAfterClose, stats.fpRejected, stats.lateResults, stats.unvisitedResults, stats.captureUs,
                stats.cacheSetupUs, stats.waitUs);
            stats = {};
        }
    }
};

// Learn which forms the ordered walk actually reached. Next frame, only those
// IDs are used as hints. The live walk still decides which tests take place.
class WeaponRayGeometry
{
    static constexpr size_t MaxShooters = 96;
    static constexpr size_t ShapesPerShooter = 8;
    static constexpr size_t ShootersPerTask = 4;
    static constexpr size_t RayCount = 5;

    struct History
    {
        std::array<u16, ShapesPerShooter> ids;
        size_t count{};
    };

    struct Shape
    {
        CCF_Skeleton* form{};
        CCF_Skeleton::RaySnapshot input;
        std::array<xr_vector<CCF_Skeleton::RayHit>, RayCount> results;
        u32 rayMask{};
    };

    struct Shooter
    {
        u16 id{};
        Fvector position;
        Fvector direction;
        float distance{};
        std::array<Fvector, RayCount> directions;
        size_t shapeCount{};
        std::array<Shape, ShapesPerShooter> shapes;
    };

    struct Chunk
    {
        Task* task{};
        std::atomic<bool> ready{false};
        size_t executor{};
        u32 tests{};
    };

    std::array<History, 65536> history{};
    std::array<u16, 65536> index{};
    std::array<Shooter, MaxShooters> shooters;
    std::array<Chunk, MaxShooters / ShootersPerTask> chunks;
    u32 frame{};
    size_t size{};
    unsigned fp{};
    size_t producer{};
    std::atomic<bool> closing{false};
    bool active{};
    u32 frames{}, queued{}, captures{}, tasks{}, remote{}, tests{}, queried{}, readyRays{}, rayMismatch{},
        matched{}, hits{}, stale{}, errors{};
    static bool Shadow()
    {
        static const bool shadow = strstr(Core.Params, "-pseq_geometry_shadow") != nullptr;
        return shadow;
    }

    static std::array<collide::ray_defs, RayCount> rays(const Shooter& shooter)
    {
        auto ray = [&](const Fvector& dir)
        {
            return collide::ray_defs(shooter.position, dir, shooter.distance, CDB::OPT_CULL, collide::rqtBoth);
        };
        const auto& d = shooter.directions;
        return {ray(d[0]), ray(d[1]), ray(d[2]), ray(d[3]), ray(d[4])};
    }

    void capture(Shooter& shooter)
    {
        shooter.shapeCount = 0;
        float yaw, pitch;
        shooter.direction.getHP(yaw, pitch);
        const float angle = PI_DIV_8 * .125f;
        auto& d = shooter.directions;
        d[0] = shooter.direction;
        d[1].setHP(yaw, pitch - angle);
        d[2].setHP(yaw, pitch + angle);
        d[3].setHP(yaw - angle, pitch);
        d[4].setHP(yaw + angle, pitch);
        const auto inputs = rays(shooter);
        const auto& hints = history[shooter.id];
        for (size_t i = 0; i < hints.count; ++i)
        {
            auto* object = Level().Objects.net_Find(hints.ids[i]);
            if (!object || object->getDestroy())
                continue;
            auto* form = smart_cast<CCF_Skeleton*>(object->GetCForm());
            if (!form)
                continue;
            auto& shape = shooter.shapes[shooter.shapeCount];
            for (const auto& ray : inputs)
            {
                if (!form->TryCaptureRay(ray, shape.input))
                    continue;
                shape.form = form;
                ++shooter.shapeCount;
                break;
            }
        }
        captures += u32(shooter.shapeCount);
    }

public:
    static WeaponRayGeometry& Get()
    {
        static WeaponRayGeometry state;
        return state;
    }

    static bool Enabled()
    {
        static const bool enabled = Shadow() || strstr(Core.Params, "-pseq_geometry_batch") != nullptr;
        return enabled;
    }

    void queue(u16 id, const Fvector& position, const Fvector& direction, float distance)
    {
        if (!history[id].count || active)
            return;
        if (frame != Device.dwFrame)
        {
            frame = Device.dwFrame;
            size = 0;
        }
        if (size == shooters.size())
            return;
        index[id] = u16(size);
        auto& shooter = shooters[size++];
        shooter.id = id;
        shooter.position = position;
        shooter.direction = direction;
        shooter.distance = distance;
    }

    void start_recording(u16 id) { history[id].count = 0; }

    void record(u16 id, ICollisionForm& form)
    {
        auto& hints = history[id];
        if (hints.count == hints.ids.size())
            return;
        const u16 candidate = form.Owner()->ID();
        const auto end = hints.ids.begin() + hints.count;
        if (std::find(hints.ids.begin(), end, candidate) == end && smart_cast<CCF_Skeleton*>(&form))
            hints.ids[hints.count++] = candidate;
    }

    bool scheduled() const { return frame == Device.dwFrame && size && TaskScheduler; }

    void begin()
    {
        ZoneScopedN("ProcessParallelSequence/weapon_ray_capture");
        active = true;
        closing.store(false, std::memory_order_relaxed);
        producer = TaskManager::GetCurrentWorkerID();
        fp = _mm_getcsr() & 0xffc0u;
        queued += u32(size);
        for (size_t first = 0; first < size; first += ShootersPerTask)
        {
            auto& chunk = chunks[first / ShootersPerTask];
            chunk.task = nullptr;
            chunk.ready.store(false, std::memory_order_relaxed);
            const size_t last = _min(first + ShootersPerTask, size);
            bool hasShapes = false;
            for (size_t i = first; i < last; ++i)
            {
                capture(shooters[i]);
                hasShapes |= shooters[i].shapeCount != 0;
            }
            if (!hasShapes)
                continue;
            chunk.task = &TaskScheduler->AddTask([this, &chunk, first, last]
            {
                ZoneScopedN("ProcessParallelSequence/weapon_ray_worker");
                chunk.executor = TaskManager::GetCurrentWorkerID();
                chunk.tests = 0;
                // A task taken by one of the game thread's waits cannot overlap the delegates.
                if (chunk.executor == producer || closing.load(std::memory_order_acquire) ||
                    (_mm_getcsr() & 0xffc0u) != fp)
                    return;
                for (size_t i = first; i < last; ++i)
                {
                    if (closing.load(std::memory_order_acquire))
                        return;
                    auto& shooter = shooters[i];
                    if (!shooter.shapeCount)
                        continue;
                    const auto inputs = rays(shooter);
                    for (size_t j = 0; j < shooter.shapeCount; ++j)
                    {
                        auto& shape = shooter.shapes[j];
                        shape.rayMask = 0;
                        for (size_t k = 0; k < inputs.size(); ++k)
                        {
                            if (!CCF_Skeleton::RaySnapshotMayHit(shape.input, inputs[k]))
                                continue;
                            CCF_Skeleton::IntersectRaySnapshot(shape.input, inputs[k], shape.results[k]);
                            shape.rayMask |= 1u << k;
                            ++chunk.tests;
                        }
                    }
                }
                chunk.ready.store(true, std::memory_order_release);
            });
        }
    }

    struct Prepared
    {
        const Shooter* shooter{};
        size_t rayIndex{};
    };

    Prepared find(u16 id, const collide::ray_defs& ray, size_t rayIndex)
    {
        if (!active)
            return {};
        ++queried;
        const size_t slot = index[id];
        if (slot >= size || shooters[slot].id != id)
            return {};
        const auto& shooter = shooters[slot];
        if (!shooter.shapeCount || !chunks[slot / ShootersPerTask].ready.load(std::memory_order_acquire))
            return {};
        if ((_mm_getcsr() & 0xffc0u) != fp || ray.range != shooter.distance || ray.flags != CDB::OPT_CULL ||
            memcmp(&ray.start, &shooter.position, sizeof(Fvector)) ||
            memcmp(&ray.dir, &shooter.directions[rayIndex], sizeof(Fvector)))
        {
            ++rayMismatch;
            return {};
        }
        ++readyRays;
        return {&shooter, rayIndex};
    }

    bool consume(const Prepared& prepared, ICollisionForm* form, const collide::ray_defs& ray,
        collide::rq_results& result)
    {
        if (!prepared.shooter)
            return false;
        for (size_t i = 0; i < prepared.shooter->shapeCount; ++i)
        {
            const auto& shape = prepared.shooter->shapes[i];
            if (shape.form != form || !(shape.rayMask & (1u << prepared.rayIndex)))
                continue;
            const auto status = shape.form->ConsumeRaySnapshot(
                shape.input, ray, shape.results[prepared.rayIndex], result, Shadow());
            if (status == CCF_Skeleton::PreparedRayResult::Stale)
            {
                ++stale;
                return false;
            }
            ++matched;
            hits += u32(result.r_count());
            if (status == CCF_Skeleton::PreparedRayResult::Mismatch)
            {
                ++errors;
                Msg("! [pseq_geometry] mismatch frame=%u npc=%u ray=%u", Device.dwFrame,
                    prepared.shooter->id, u32(prepared.rayIndex));
            }
            return true;
        }
        return false;
    }

    void end()
    {
        ZoneScopedN("ProcessParallelSequence/weapon_ray_join");
        closing.store(true, std::memory_order_release);
        for (size_t i = 0; i < size; i += ShootersPerTask)
        {
            auto& chunk = chunks[i / ShootersPerTask];
            if (!chunk.task)
                continue;
            TaskScheduler->Wait(*chunk.task);
            ++tasks;
            remote += chunk.tests != 0;
            tests += chunk.tests;
        }
        active = false;
        if (++frames != 64 && !errors)
            return;
        Msg("* [pseq_geometry] shadow=%d frames=%u queued=%u captures=%u tasks=%u remote=%u tests=%u "
            "queried=%u ready_rays=%u different_rays=%u consumed=%u hits=%u stale=%u errors=%u",
            int(Shadow()), frames, queued, captures, tasks, remote, tests, queried, readyRays, rayMismatch,
            matched, hits, stale, errors);
        frames = queued = captures = tasks = remote = tests = queried = readyRays = rayMismatch = 0;
        matched = hits = stale = errors = 0;
    }
};

class EarlyFireCandidates
{
public:
    enum class Skip : u8 { Unseen, Weapon, Animation, Sniper, Movement, InvalidAim, Capacity, Count };

private:
    struct Rejection
    {
        u32 frame{};
        Skip reason{};
    };
    std::array<Rejection, 65536> rejected{};
    static constexpr size_t MaxShooters = 96;
    static constexpr size_t ShootersPerTask = 4;

    struct Job
    {
        u16 id{};
        Fvector position, direction;
        float distance{}, cut{};
        ISpatial_DB::FireConeResult result;
        bool requested{}, used{}, workerFpMismatch{};
        std::atomic<bool> ready{false};
    };

    ISpatial_DB::FireConeTree tree;
    std::array<Job, MaxShooters> jobs;
    std::array<u16, 65536> index{};
    std::array<Task*, MaxShooters / ShootersPerTask> tasks{};
    u32 frame{};
    size_t count{};
    unsigned fp{};
    size_t producer{};
    bool active{};
    std::atomic<bool> closing{false};
    u32 frames{}, queued{}, completed{}, queries{}, ready{}, reused{}, compared{}, changes{}, candidates{}, errors{};
    u64 snapshotItems{};
    using Clock = std::chrono::steady_clock;
    using Microseconds = std::chrono::duration<double, std::micro>;
    struct Diagnostics
    {
        std::array<u32, size_t(Skip::Count)> skipped{};
        u32 missing{}, fpMismatch{}, range{}, cut{}, origin{}, direction{}, late{};
        u32 unrequested{}, unusedCompleted{}, usedJobs{}, workerFp{};
        double captureUs{}, submitUs{}, waitUs{}, validateUs{};
    } stats;

public:
    static EarlyFireCandidates& Get()
    {
        static EarlyFireCandidates state;
        return state;
    }

    static bool RawShadow()
    {
        static const bool shadow = strstr(Core.Params, "-ff_candidates_early_shadow") != nullptr;
        return shadow;
    }

    static bool Shadow()
    {
        static const bool shadow = RawShadow() || strstr(Core.Params, "-ff_candidates_early_verify") != nullptr;
        return shadow;
    }

    static bool Enabled()
    {
        static const bool enabled = Shadow() || strstr(Core.Params, "-ff_candidates_early") != nullptr;
        return enabled;
    }

    void reject(u16 id, Skip reason)
    {
        if (!active)
            rejected[id] = {Device.dwFrame, reason};
    }

    void queue(u16 id, const Fvector& position, const Fvector& direction, float distance, float cut)
    {
        if (active)
            return;
        if (frame != Device.dwFrame)
        {
            frame = Device.dwFrame;
            count = 0;
        }
        if (count == jobs.size())
            return reject(id, Skip::Capacity);
        index[id] = u16(count);
        auto& job = jobs[count++];
        job.requested = job.used = job.workerFpMismatch = false;
        job.id = id;
        job.position = position;
        job.direction = direction;
        job.distance = distance;
        job.cut = cut;
    }

    bool scheduled() const
    {
        return frame == Device.dwFrame && count >= 2 && TaskScheduler && TaskScheduler->GetPoolWorkersCount();
    }

    void begin()
    {
        ZoneScopedN("FriendlyFireCandidates/sequence_begin");
        active = true;
        closing.store(false, std::memory_order_relaxed);
        producer = TaskManager::GetCurrentWorkerID();
        fp = _mm_getcsr() & 0xffc0u;
        queued += u32(count);
        const auto start = Clock::now();
        g_pGamePersistent->SpatialSpace.capture_fire_cone_tree(tree);
        const auto captured = Clock::now();
        stats.captureUs += Microseconds(captured - start).count();
        snapshotItems += tree.items.size();
        for (size_t first = 0; first < count; first += ShootersPerTask)
        {
            const size_t last = _min(first + ShootersPerTask, count);
            for (size_t i = first; i < last; ++i)
                jobs[i].ready.store(false, std::memory_order_relaxed);
            tasks[first / ShootersPerTask] = &TaskScheduler->AddTask([this, first, last]
            {
                ZoneScopedN("FriendlyFireCandidates/sequence_worker");
                if (TaskManager::GetCurrentWorkerID() == producer)
                    return;
                if ((_mm_getcsr() & 0xffc0u) != fp)
                {
                    for (size_t i = first; i < last; ++i)
                        jobs[i].workerFpMismatch = true;
                    return;
                }
                for (size_t i = first; i < last && !closing.load(std::memory_order_acquire); ++i)
                {
                    auto& job = jobs[i];
                    const auto frustum = make_fire_cone(job.position, job.direction, job.distance, job.cut);
                    ISpatial_DB::prepare_fire_cone(tree, frustum, job.result);
                    job.ready.store(true, std::memory_order_release);
                }
            });
        }
        stats.submitUs += Microseconds(Clock::now() - captured).count();
    }

    const ISpatial_DB::FireConeResult* find(u16 id, const Fvector& position, const Fvector& direction,
        float distance, float cut)
    {
        if (!active)
            return nullptr;
        ++queries;
        const size_t slot = index[id];
        if (slot >= count || jobs[slot].id != id)
        {
            ++stats.missing;
            const auto& entry = rejected[id];
            ++stats.skipped[size_t(entry.frame == frame ? entry.reason : Skip::Unseen)];
            return nullptr;
        }
        auto& job = jobs[slot];
        job.requested = true;
        // Count only the first failed condition per query. A job may serve multiple queries.
        if ((_mm_getcsr() & 0xffc0u) != fp)
            ++stats.fpMismatch;
        else if (job.distance != distance)
            ++stats.range;
        else if (job.cut != cut)
            ++stats.cut;
        else if (memcmp(&job.position, &position, sizeof(Fvector)))
            ++stats.origin;
        else if (memcmp(&job.direction, &direction, sizeof(Fvector)))
            ++stats.direction;
        else if (!job.ready.load(std::memory_order_acquire))
            ++stats.late;
        else
        {
            job.used = true;
            ++ready;
            return &job.result;
        }
        return nullptr;
    }

    void collect(const ISpatial_DB::FireConeResult& prepared, const CFrustum& frustum, stalker_ff_context& ctx)
    {
        const auto start = Clock::now();
        reused += g_pGamePersistent->SpatialSpace.q_prepared_fire_cone(
            ctx.spatial, Shadow() ? &ctx.referenceSpatial : nullptr, frustum, tree, prepared);
        stats.validateUs += Microseconds(Clock::now() - start).count();
        if (RawShadow() && !std::equal(prepared.ordered.begin(), prepared.ordered.end(),
                ctx.referenceSpatial.begin(), ctx.referenceSpatial.end(),
                [&](u32 slot, const ISpatial* handle) { return tree.handles[slot] == handle; }))
            ++changes;
    }

    void check(u16 id, const stalker_ff_context& ctx, u32 snapshotActor)
    {
        ++compared;
        candidates += u32(ctx.candidates.size());
        if (ctx.spatial == ctx.referenceSpatial && snapshotActor == ctx.actor_index &&
            std::equal(ctx.candidates.begin(), ctx.candidates.end(),
                ctx.snapshotCandidates.begin(), ctx.snapshotCandidates.end(),
                [](const auto& a, const auto& b) { return a.cform == b.cform; }))
            return;
        ++errors;
        Msg("! [ff_candidates_early] mismatch frame=%u npc=%u spatial=%zu reference=%zu",
            Device.dwFrame, id, ctx.spatial.size(), ctx.referenceSpatial.size());
    }

    void end()
    {
        ZoneScopedN("FriendlyFireCandidates/sequence_end");
        const auto start = Clock::now();
        closing.store(true, std::memory_order_release);
        for (size_t first = 0; first < count; first += ShootersPerTask)
            TaskScheduler->Wait(*tasks[first / ShootersPerTask]);
        stats.waitUs += Microseconds(Clock::now() - start).count();
        for (size_t i = 0; i < count; ++i)
        {
            const auto& job = jobs[i];
            const bool done = job.ready.load(std::memory_order_relaxed);
            completed += done;
            stats.unrequested += !job.requested;
            stats.usedJobs += job.used;
            stats.unusedCompleted += done && !job.used;
            stats.workerFp += job.workerFpMismatch;
        }
        active = false;
        if (++frames != 64 && !errors)
            return;
        Msg("* [ff_candidates_early] shadow=%d frames=%u queued=%u completed=%u queries=%u ready=%u reused=%u "
            "compared=%u candidates=%u changes=%u errors=%u snapshot_items=%llu raw_shadow=%d",
            int(Shadow()), frames, queued, completed, queries, ready, reused, compared, candidates, changes, errors,
            static_cast<unsigned long long>(snapshotItems), int(RawShadow()));
        frames = queued = completed = queries = ready = reused = compared = candidates = changes = errors = 0;
        Msg("* [ff_early_cost] missing=%u fp=%u range=%u cut=%u origin=%u direction=%u late=%u "
            "unrequested=%u used_jobs=%u unused_completed=%u worker_fp=%u "
            "capture_us=%.2f submit_us=%.2f wait_us=%.2f validate_us=%.2f",
            stats.missing, stats.fpMismatch, stats.range, stats.cut, stats.origin, stats.direction, stats.late,
            stats.unrequested, stats.usedJobs, stats.unusedCompleted, stats.workerFp,
            stats.captureUs, stats.submitUs, stats.waitUs, stats.validateUs);
        const auto& skip = stats.skipped;
        Msg("* [ff_early_missing] unseen=%u weapon=%u animation=%u sniper=%u movement=%u invalid=%u capacity=%u",
            skip[size_t(Skip::Unseen)], skip[size_t(Skip::Weapon)], skip[size_t(Skip::Animation)],
            skip[size_t(Skip::Sniper)], skip[size_t(Skip::Movement)],
            skip[size_t(Skip::InvalidAim)], skip[size_t(Skip::Capacity)]);
        stats = {};
        snapshotItems = 0;
    }
};
} // namespace
#endif

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
// The spatial result, static traces and geometry predictions are one publication.
// Workers use entity addresses as identity tokens only.
namespace fire_pipeline
{
bool verify()
{
    static const bool on = strstr(Core.Params, "-oh_pipeline_verify") != nullptr;
    return on;
}

bool enabled()
{
    static const bool on = Spatial::useFirePipeline(Core.Params);
    return on;
}

struct World
{
    // One gate per level. Unload waits only for active readers, never queued tasks.
    std::shared_mutex gate;
    bool closed{};
    const CDB::MODEL* level{};
    xr_vector<u8> opaque;
};

bool buildPoses()
{
    static const bool enabled = strstr(Core.Params, "-oh_build_poses") != nullptr;
    return enabled;
}

bool overlapNonRT()
{
    static const bool enabled = !buildPoses() && strstr(Core.Params, "-pseq_nonrt") != nullptr;
    return enabled;
}

struct Plan;
struct Pose;
struct Sample;

// Only use a remembered ID to locate a live object. A snapshot handle
// is an opaque key and is never dereferenced.
struct Hint
{
    const ISpatial* key{};
    u16 id{};
};
Hint& poseHint(const ISpatial* key)
{
    static std::array<Hint, 4096> hints{};
    const auto bits = reinterpret_cast<uintptr_t>(key);
    return hints[((bits >> 4) ^ (bits >> 16)) % hints.size()];
}

struct Slot
{
    std::atomic<Sample*> requests{};
    // Early workers race the regular GameThread capture for one writer
    // of Sample::hits. The winner publishes results separately via Pose::ready.
    std::atomic<Pose*> pose{};
};

struct Sample
{
    float enter[5];
    Slot* slot{};
    Sample* next{};
    const Plan* plan{};
    const xr_vector<CCF_Skeleton::RayHit>* hits[5]{};
};

struct Pose
{
    CCF_Skeleton* form{};
    CCF_Skeleton::RaySnapshot shape;
    std::atomic<bool> ready{};
    Sample* requests{};
    Pose* next{};
    const ISpatial* ownerKey{};
    bool early{};
    u32 tests{};
    u64 started{}, ended{};
    std::deque<xr_vector<CCF_Skeleton::RayHit>> results;
    const std::atomic<bool>* stop{};
    unsigned fp{};
    void run();
};

struct Stream
{
    std::unique_ptr<Slot[]> slots;
    std::deque<Pose> poses;
    std::weak_ptr<void> owner;
    const std::atomic<bool>* stop{};
    unsigned fp{};
    Pose* pending{};
    unsigned count{};

    bool enqueue(Slot& slot, CCF_Skeleton* form, CCF_Skeleton::RaySnapshot&& shape, Sample* requests, bool early)
    {
        auto& pose = poses.emplace_back();
        pose.form = form;
        pose.shape = std::move(shape);
        pose.requests = requests;
        pose.stop = stop;
        pose.fp = fp;
        pose.early = early;
        Pose* expected = nullptr;
        if (!slot.pose.compare_exchange_strong(expected, &pose, std::memory_order_release, std::memory_order_relaxed))
        {
            poses.pop_back();
            return false;
        }
        pose.next = pending;
        pending = &pose;
        static const unsigned grain = strstr(Core.Params, "-oh_pose4") ? 4 : 8;
        if (++count == grain)
            submit();
        return true;
    }

    void submit()
    {
        if (!pending)
            return;
        auto lifetime = owner.lock();
        if (!lifetime)
            return;
        TaskScheduler->AddTask([lifetime, head = pending]
        {
            ZoneScopedN("ObjectHandler_Prepare/current_poses");
            if (xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker ||
                (_mm_getcsr() & 0xffc0u) != head->fp)
                return;
            for (auto* p = head; p && !p->stop->load(std::memory_order_relaxed); p = p->next)
                p->run();
        });
        pending = nullptr;
        count = 0;
    }
};


struct Trace
{
    Fvector direction;
    float range{};
    collide::rq_results hits;
    bool valid{};
};

struct Order
{
    // Indices into Plan::samples in traversal order and their sorted permutation.
    xr_vector<u32> input;
    xr_vector<stalker_ff_entry> sorted;
};

struct Plan
{
    const ISpatial* shooter{};
    bool due{};
    xr_vector<u32> firstSlots;
    std::unique_ptr<Order[]> orders;
    std::atomic<bool> ordered{};
    u64 started{}, ended{};
    Trace rays[5];
    xr_vector<Sample> samples;
    std::atomic<bool> finished{};
    Fvector origin;
    float length{};
    const ISpatial_DB::FireConeTree* tree{};
    const ISpatial_DB::FireConeResult* cone{};

    void sort(const ISpatial* self)
    {
        started = xray::perf::Ticks();
        orders = std::make_unique<Order[]>(5);
        for (u32 j = 0; j < samples.size(); ++j)
        {
            if (tree->handles[cone->ordered[j]] == self)
                continue;
            for (u32 n = 0; n < 5; ++n)
            {
                const float t = samples[j].enter[n];
                if (t == flt_max)
                    continue;
                auto& o = orders[n];
                o.input.push_back(j);
                if (t == -flt_max || t < rays[n].range)
                    o.sorted.push_back({t == -flt_max ? 0.f : _max(0.f, t - stalker_ff_order_margin), j});
            }
        }
        for (u32 n = 0; n < 5; ++n)
            sort_ff_entries(orders[n].sorted);
        ended = xray::perf::Ticks();
        ordered.store(true, std::memory_order_release);
    }

    struct StaticWalk
    {
        const World& world;
        Trace& trace;
        float blocker;
        static bool visit(void* p, u32 id, float t)
        {
            auto& w = *static_cast<StaticWalk*>(p);
            w.trace.hits.append_result(nullptr, t, int(id), false);
            const auto m = w.world.level->get_tris()[id].material;
            if (m >= w.world.opaque.size())
            {
                w.trace.valid = false;
                return true;
            }
            if (t >= w.blocker || !w.world.opaque[m])
                return true;
            w.blocker = t;
            return false;
        }
    };

    static float entry(const Fsphere& sphere, const Fvector& start, const Fvector& dir, float distance)
    {
        int count;
        float t[2];
        const auto side = sphere.intersect(start, dir, distance, count, t);
        if (side == Fsphere::rpOriginInside)
            return -flt_max;
        return side == Fsphere::rpOriginOutside && t[0] < distance ? t[0] : flt_max;
    }

    void prepare(const World& world, Stream& stream, const ISpatial_DB::FireConeTree& snapshot,
        const ISpatial_DB::FireConeResult& visible, const Fvector& start, const Fvector& aim, float distance, float cut)
    {
        ZoneScopedN("ObjectHandler_Prepare/five_rays");
        tree = &snapshot;
        cone = &visible;
        float y, p;
        aim.getHP(y, p);
        const float angle = PI_DIV_8 * .125f;
        rays[0].direction = aim;
        rays[1].direction.setHP(y, p - angle);
        rays[2].direction.setHP(y, p + angle);
        rays[3].direction.setHP(y - angle, p);
        rays[4].direction.setHP(y + angle, p);
        for (auto& r : rays)
        {
            r.range = _min(distance, cut);
            r.valid = true;
            StaticWalk walk{world, r, r.range};
            CDB::detail::visit_ray_culled(*world.level, start, r.direction, r.range,
                StaticWalk::visit, &walk, CDB::detail::RayLimit::Clip);
            if (r.hits.r_count() > 1)
            {
                r.hits.r_sort();
                const auto& hits = r.hits.r_results();
                if (walk.blocker < r.range)
                    for (size_t i = 1; i < hits.size() && hits[i].range <= walk.blocker; ++i)
                        if (hits[i - 1].range == hits[i].range)
                            r.valid = false; // serial tie handling
            }
        }

        // Each slot has a producer list for one spatial object. Link only
        // after filling the entire sample. Reserve prevents pointer movement.
        origin = start;
        length = distance;
        samples.reserve(visible.ordered.size());
        for (u32 slot : visible.ordered)
        {
            const auto& sphere = snapshot.items[slot].sphere;
            auto& s = samples.emplace_back();
            bool reached = false;
            for (u32 i = 0; i < 5; ++i)
            {
                const auto& r = rays[i];
                s.enter[i] = entry(sphere, start, r.direction, distance);
                reached |= s.enter[i] < r.range;
            }
            if (!reached)
                continue;
            s.plan = this;
            s.slot = &stream.slots[slot];
            auto& head = s.slot->requests;
            s.next = head.load(std::memory_order_relaxed);
            while (!head.compare_exchange_weak(s.next, &s, std::memory_order_acq_rel, std::memory_order_relaxed))
            {}
            if (!s.next && (overlapNonRT() || buildPoses()))
                firstSlots.push_back(slot);
        }
    }
};

void Pose::run()
{
    static const xr_vector<CCF_Skeleton::RayHit> empty;
    if (early)
        started = xray::perf::Ticks();
    xr_vector<CCF_Skeleton::RayHit> out;
    for (auto* sample = requests; sample; sample = sample->next)
    {
        const auto& plan = *sample->plan;
        if (plan.finished.load(std::memory_order_relaxed) || (ownerKey && (!plan.due || plan.shooter == ownerKey)))
            continue;
        for (u32 i = 0; i < 5; ++i)
        {
            const auto& r = plan.rays[i];
            if (sample->enter[i] >= r.range)
                continue;
            const collide::ray_defs ray(plan.origin, r.direction, plan.length, CDB::OPT_CULL, collide::rqtBoth);
            if (!CCF_Skeleton::RaySnapshotMayHit(shape, ray))
            {
                static const bool boundsMiss = strstr(Core.Params, "-oh_bounds_miss") != nullptr;
                if (boundsMiss)
                    sample->hits[i] = &empty;
                continue;
            }
            CCF_Skeleton::IntersectRaySnapshot(shape, ray, out);
            ++tests;
            sample->hits[i] = out.empty() ? &empty : &results.emplace_back(std::move(out));
        }
    }
    if (early)
        ended = xray::perf::Ticks();
    ready.store(true, std::memory_order_release);
}


struct Stats
{
    u32 picks{}, rays{}, statics{}, ordered{}, repaired{}, matched{}, exact{}, stale{}, captured{}, errors{};
    u32 unbound{}, noSlot{}, noPose{}, changed{}, late{}, missingHit{};
    u32 atLogic{}, atNonRT{}, atSequence{};
    u32 launched{}, done{}, byNonRT{}, used{}, tasks{};
    u32 compactRays{}, probes{}, poses{}, earlyHits{}, tests{}, readyPoses{};
    u64 poseOverlap{}, capture{}, copyTicks{};
    u32 published{}, collisions{}, busy{}, due{}, fast{}, full{}, failures{};
    u64 submit{}, worker{}, overlap{}, begin{};

    void flush()
    {
        if (fast || full || failures)
            Msg("* [pose_revision] fast=%u full=%u errors=%u", fast, full, failures);
        if (buildPoses())
            Msg("* [build_poses] published=%u collisions=%u busy=%u due=%u copy_ms=%.3f",
                published, collisions, busy, due, xray::perf::TicksToMilliseconds(copyTicks));
        if (overlapNonRT() || buildPoses())
            Msg("* [pose_nonrt] probes=%u poses=%u ready=%u tests=%u hits=%u capture_ms=%.3f shared_ms=%.3f",
                probes, poses, readyPoses, tests, earlyHits, xray::perf::TicksToMilliseconds(capture),
                xray::perf::TicksToMilliseconds(poseOverlap));
        if (overlapNonRT())
            Msg("* [pseq_nonrt] tasks=%u plans=%u done=%u by_nonrt=%u compact=%u used=%u submit_ms=%.3f worker_ms=%.3f overlap_ms=%.3f",
                tasks, launched, done, byNonRT, compactRays, used, xray::perf::TicksToMilliseconds(submit),
                xray::perf::TicksToMilliseconds(worker), xray::perf::TicksToMilliseconds(overlap));
        Msg("* [oh_miss] unbound=%u no_slot=%u no_pose=%u changed=%u late=%u missing_hit=%u stale=%u used=%u",
            unbound, noSlot, noPose, changed, late, missingHit, stale, exact);
        Msg("* [oh_pipeline] verify=%u picks=%u rays=%u static=%u ordered=%u repaired=%u matched=%u "
            "exact=%u stale=%u captured=%u errors=%u logic=%u nonrt=%u sequence=%u",
            u32(verify()), picks, rays, statics, ordered, repaired, matched, exact, stale, captured, errors,
            atLogic, atNonRT, atSequence);
        *this = {};
    }
} stats;

struct Binding
{
    const Sample* sample;
};

struct Apply
{
    Plan* plan{};
    Stream* stream{};
    size_t cursor{};
    xr_vector<Binding> bindings;
    xr_vector<u32> live, changed;
    bool compact{};
    xr_vector<stalker_ff_entry> reference;

    void start(Plan& source, Stream& record)
    {
        plan = &source;
        stream = &record;
        bindings.clear();
        compact = plan->ordered.load(std::memory_order_acquire);
        if (compact)
        {
            live.assign(plan->samples.size(), u32(-1));
            changed.clear();
        }
        cursor = 0;
        ++stats.picks;
    }

    void bind(ISpatial* handle, const Fsphere& sphere)
    {
        const auto& order = plan->cone->ordered;
        const auto& tree = *plan->tree;
        // Realign after small edits. Larger changes just run the local sphere test.
        const auto end = std::min(cursor + 8, order.size());
        for (auto i = cursor; i < end; ++i)
        {
            if (tree.handles[order[i]] != handle)
                continue;
            cursor = i + 1;
            if (!memcmp(&sphere, &tree.items[order[i]].sphere, sizeof(sphere)))
            {
                if (compact)
                    live[i] = u32(bindings.size());
                bindings.push_back({&plan->samples[i]});
                ++stats.matched;
                return;
            }
            break;
        }
        if (compact)
            changed.push_back(u32(bindings.size()));
        bindings.push_back({nullptr});
        ++stats.repaired;
    }

    void mismatch(pcstr phase)
    {
        ++stats.errors;
        Msg("! [oh_pipeline] mismatch frame=%u phase=%s", Device.dwFrame, phase);
    }

    void order(const xr_vector<stalker_ff_candidate>& candidates, const collide::ray_defs& ray, u32 n,
        float range, xr_vector<stalker_ff_entry>& entries, u32& skipped)
    {
        entries.clear();
        const auto append = [&](u32 i, float t)
        {
            if (t == flt_max)
                return;
            if (t != -flt_max && t >= range)
                ++skipped;
            else
                entries.push_back({t == -flt_max ? 0.f : _max(0.f, t - stalker_ff_order_margin), i});
        };
        if (compact)
        {
            ++stats.compactRays;
            const auto& o = plan->orders[n];
            bool unchanged = range == plan->rays[n].range;
            for (u32 j : o.input)
            {
                const float t = plan->samples[j].enter[n];
                if (live[j] != u32(-1))
                    append(live[j], t);
                else if (t == -flt_max || t < range)
                    unchanged = false;
            }
            const auto matched = entries.size();
            for (u32 i : changed)
                append(i, Plan::entry(candidates[i].sphere, ray.start, ray.dir, ray.range));

            // Bind advances monotonically. Preserve the exact input order of std::sort
            // when a changed sphere adds a candidate, including equal entry distances.
            if (unchanged && entries.size() == matched && matched == o.sorted.size())
            {
                ++stats.used;
                for (size_t i = 0; i < matched; ++i)
                    entries[i] = {o.sorted[i].t, live[o.sorted[i].index]};
            }
            else
            {
                if (entries.size() != matched)
                    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.index < b.index; });
                sort_ff_entries(entries);
            }
        }
        else
        {
            for (u32 i = 0; i < candidates.size(); ++i)
            {
                const auto* s = bindings[i].sample;
                append(i, s ? s->enter[n] : Plan::entry(candidates[i].sphere, ray.start, ray.dir, ray.range));
            }
            sort_ff_entries(entries);
        }
        ++stats.ordered;
        if (verify())
        {
            u32 serial = 0;
            ObjectHandlerBatch::gather(candidates, ray.start, ray.dir, ray.range, range, reference, serial);
            if (serial != skipped || !std::equal(reference.begin(), reference.end(), entries.begin(), entries.end(),
                    [](const auto& a, const auto& b) { return a.index == b.index && a.t == b.t; }))
                mismatch("order");
            entries.swap(reference);
            skipped = serial;
        }
    }

    bool consume(u32 index, u32 n, ICollisionForm* form, const collide::ray_defs& ray, collide::rq_results& result)
    {
        const auto* s = bindings[index].sample;
        if (!s || !s->slot)
        {
            ++(s ? stats.noSlot : stats.unbound);
            return false;
        }
        const auto* pose = s->slot->pose.load(std::memory_order_acquire);
        if (!pose || pose->form != form)
        {
            ++(pose ? stats.changed : stats.noPose);
            return false;
        }
        if (!pose->ready.load(std::memory_order_acquire))
        {
            ++stats.late;
            return false;
        }
        if (!s->hits[n])
        {
            ++stats.missingHit;
            return false;
        }
        const auto status = pose->form->ConsumeRaySnapshot(pose->shape, ray, *s->hits[n], result, verify());
        if (status == CCF_Skeleton::PreparedRayResult::Stale)
        {
            ++stats.stale;
            return false;
        }
        if (status == CCF_Skeleton::PreparedRayResult::Mismatch)
            mismatch("exact");
        if (verify() && s->hits[n]->empty() && !CCF_Skeleton::RaySnapshotMayHit(pose->shape, ray))
        {
            Level().ObjectSpace.RayQuery(result, form, ray);
            if (!result.r_results().empty())
                mismatch("bounds_miss");
        }
        ++stats.exact;
        stats.earlyHits += pose->early;
        return true;
    }

    void record(u32 index, ICollisionForm* form, const collide::ray_defs& ray)
    {
        const auto* s = bindings[index].sample;
        if (!s || !s->slot || s->slot->pose.load(std::memory_order_relaxed))
            return;
        auto& slot = *s->slot;
        auto* requests = slot.requests.load(std::memory_order_acquire);
        if (!requests || (!requests->next && requests->plan == plan))
            return;
        auto* skeleton = smart_cast<CCF_Skeleton*>(form);
        CCF_Skeleton::RaySnapshot shape;
        if (!skeleton || !skeleton->TryCaptureRay(ray, shape))
            return;
        // Never start BuildState or CalculateBones for speculation. Only a
        // successful live test can publish this frame's geometry to another job.
        if (overlapNonRT())
        {
            auto* owner = form->Owner();
            poseHint(owner) = {owner, owner->ID()};
        }
        if (stream->enqueue(slot, skeleton, std::move(shape), requests, false))
            ++stats.captured;
    }

    void finish()
    {
        if (plan)
        {
            plan->finished.store(true, std::memory_order_relaxed);
            stream->submit();
            plan = nullptr;
            stream = nullptr;
        }
    }


};
thread_local Apply apply;
}
#endif


static u32 collect_fire_candidates(const xr_vector<ISpatial*>& spatial, xr_vector<stalker_ff_candidate>& candidates,
    const CAI_Stalker* self, IGameObject* actor, bool applyCut)
{
    u32 actorIndex = u32(-1);
    candidates.clear();
    for (size_t i = 0; i < spatial.size(); ++i)
    {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
        constexpr size_t lookahead = 12;
        if (i + lookahead < spatial.size())
            _mm_prefetch(reinterpret_cast<const char*>(spatial[i + lookahead]), _MM_HINT_T0);
#endif
        ISpatial* entry = spatial[i];
        IGameObject* object = entry->dcast_GameObject();
        if (!object || object == self)
            continue;
        ICollisionForm* form = object->GetCForm();
        if (!form || form->Type() != cftObject)
            continue;
        if (object == actor)
            actorIndex = u32(candidates.size());
        candidates.push_back({form, entry->GetSpatialData().sphere, object});
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        if (fire_pipeline::apply.plan)
            fire_pipeline::apply.bind(entry, candidates.back().sphere);
#endif
    }

    // The actor stays a candidate behind the shortened cone.
    if (applyCut && actor && actorIndex == u32(-1))
    {
        ICollisionForm* form = actor->GetCForm();
        if (form && form->Type() == cftObject && (actor->GetSpatialData().type & STYPE_COLLIDEABLE))
        {
            actorIndex = u32(candidates.size());
            candidates.push_back({form, actor->GetSpatialData().sphere, actor});
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
            if (fire_pipeline::apply.plan)
                fire_pipeline::apply.bind(nullptr, candidates.back().sphere);
#endif
        }
    }
    return actorIndex;
}

// Gathers the candidates of one pick: the objects RayQuery would test (collidable game objects with an object
// collision form, the stalker itself left out) whose bounding sphere touches the cone around the aim direction.
// With the cut (G2b) the cone ends at the cut and the actor is added wherever it is (each ray tests its sphere)
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
static bool recentQuery(const CAI_Stalker*, const Fvector&, const Fvector&, float, float, const CFrustum&,
    stalker_ff_context&);
static u64 depQueryStart(const CAI_Stalker* owner);
static void depQueryEnd(u64 start, const Fvector&, const Fvector&, float, float, const xr_vector<ISpatial*>&);
#endif

void stalker_ff_gather(
    const CAI_Stalker* self, const Fvector& position, const Fvector& direction, float distance, float cut)
{
    stalker_ff_context& ctx = stalker_ff;
    ctx.cut = cut;
    ctx.apply_cut = cut < distance;
    PERF_INC(npc_ff_checks);
    PERF_SCOPE(npc_ff_gather); // 24-critical-path.md, M11: the spatial part of npc/ff/pick
#if XR_PERF_METRICS
    FirePickPhase profile(&FirePickStats::gather);
#endif

    const CFrustum frustum = make_fire_cone(position, direction, distance, cut);

    IGameObject* actor = nullptr;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    static const bool shadow = strstr(Core.Params, "-ff_candidates_shadow") != nullptr;
    static const bool enabled = shadow || strstr(Core.Params, "-ff_candidates_batch") != nullptr;
    const bool objectHandler = xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler;
    auto* early = objectHandler && EarlyFireCandidates::Enabled() ? &EarlyFireCandidates::Get() : nullptr;
    const auto* prepared = early ? early->find(self->ID(), position, direction, distance, cut) : nullptr;
    if (objectHandler && recentQuery(self, position, direction, distance, cut, frustum, ctx))
    {
        actor = Actor();
        ctx.actor_index = collect_fire_candidates(ctx.spatial, ctx.candidates, self, actor, ctx.apply_cut);
    }
    else if (prepared)
    {
        SpatialCallerDefault spatial_caller(SpatialQueryCaller::ray);
        early->collect(*prepared, frustum, ctx);
        actor = Actor();
        if (EarlyFireCandidates::Shadow())
        {
            ctx.actor_index = collect_fire_candidates(ctx.referenceSpatial, ctx.candidates, self, actor, ctx.apply_cut);
            const auto snapshotActor =
                collect_fire_candidates(ctx.spatial, ctx.snapshotCandidates, self, actor, ctx.apply_cut);
            early->check(self->ID(), ctx, snapshotActor);
            ctx.referenceSpatial.clear();
            ctx.snapshotCandidates.clear();
        }
        else
            ctx.actor_index = collect_fire_candidates(ctx.spatial, ctx.candidates, self, actor, ctx.apply_cut);
    }
    else if (enabled && TaskScheduler && objectHandler)
    {
        struct Totals
        {
            u32 calls{}, remote{}, spatial{}, candidates{}, compared{}, errors{};
        };
        thread_local Totals totals;
        SpatialCallerDefault spatial_caller(SpatialQueryCaller::ray);
        const bool remote = g_pGamePersistent->SpatialSpace.q_fire_cone_snapshot(
            ctx.spatial, shadow ? &ctx.referenceSpatial : nullptr, STYPE_COLLIDEABLE, frustum);
        actor = Actor();
        if (shadow)
        {
            ctx.actor_index = collect_fire_candidates(ctx.referenceSpatial, ctx.candidates, self, actor, ctx.apply_cut);
            const auto snapshotActor =
                collect_fire_candidates(ctx.spatial, ctx.snapshotCandidates, self, actor, ctx.apply_cut);
            ++totals.compared;
            const auto sameCandidate = [](const stalker_ff_candidate& a, const stalker_ff_candidate& b)
            {
                return a.cform == b.cform;
            };
            if (ctx.spatial != ctx.referenceSpatial || snapshotActor != ctx.actor_index ||
                !std::equal(ctx.candidates.begin(), ctx.candidates.end(),
                    ctx.snapshotCandidates.begin(), ctx.snapshotCandidates.end(), sameCandidate))
            {
                ++totals.errors;
                Msg("! [ff_candidates] mismatch frame=%u npc=%u spatial=%zu reference=%zu candidates=%zu ray_candidates=%zu",
                    Device.dwFrame, self->ID(), ctx.spatial.size(), ctx.referenceSpatial.size(),
                    ctx.snapshotCandidates.size(), ctx.candidates.size());
            }
            ctx.referenceSpatial.clear();
            ctx.snapshotCandidates.clear();
        }
        else
            ctx.actor_index = collect_fire_candidates(ctx.spatial, ctx.candidates, self, actor, ctx.apply_cut);
        ++totals.calls;
        totals.remote += remote;
        totals.spatial += u32(ctx.spatial.size());
        totals.candidates += u32(ctx.candidates.size());
        if (totals.calls >= 512 || totals.errors)
        {
            Msg("* [ff_candidates] shadow=%d calls=%u remote=%u spatial=%u candidates=%u compared=%u errors=%u",
                int(shadow), totals.calls, totals.remote, totals.spatial, totals.candidates, totals.compared, totals.errors);
            totals = {};
        }
    }
    else
#endif
    {
        // counted as spatial/q_frustum/ray: it stands for the q_ray of the rays
        SpatialCallerDefault spatial_caller(SpatialQueryCaller::ray);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        const u64 start = depQueryStart(self);
#endif
        g_pGamePersistent->SpatialSpace.q_frustum(ctx.spatial, 0, STYPE_COLLIDEABLE, frustum);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        if (start)
            depQueryEnd(start, position, direction, distance, cut, ctx.spatial);
#endif
        actor = Actor();
        ctx.actor_index = collect_fire_candidates(ctx.spatial, ctx.candidates, self, actor, ctx.apply_cut);
    }
    ctx.spatial.clear();
    PERF_ADD(npc_ff_candidates, ctx.candidates.size());
}

// A fully opaque static hit bounds the remaining tree walk. It is not necessarily the nearest hit.
// Keep it in the sorted merge: an ally, an enemy or enough translucent layers may stop the ray sooner.
struct stalker_ff_static_trace
{
    CAI_Stalker& self;
    collide::rq_results& hits;
    float blocker;
};

bool stalker_ff_static_hit(void* context, u32 id, float distance)
{
    auto& trace = *static_cast<stalker_ff_static_trace*>(context);
    trace.hits.append_result(nullptr, distance, static_cast<int>(id), false);
    const CDB::MODEL* model = Level().ObjectSpace.GetStaticModel();
    const CDB::TRI* tris = Level().ObjectSpace.GetStaticTris();
    const SGameMtl* mtl = (model && tris && id < model->get_tris_count()) ?
        GMLib.GetMaterialByIdx(tris[id].material) : nullptr;
    if (distance >= trace.blocker ||
        (mtl && game_mtl_ray::is_bullet_passable(mtl->Flags.get(), mtl->fShootFactor)) ||
        trace.self.feel_vision_mtl_transp(nullptr, id) != 0.f)
        return true;

    trace.blocker = distance;
    return false; // Clip the static walk only, never the object tests.
}

bool stalker_ff_clipped_hits(CAI_Stalker& self, const collide::ray_defs& ray, float range, collide::rq_results& hits)
{
    hits.r_clear();
    stalker_ff_static_trace trace{ self, hits, range };
    CDB::detail::visit_ray_culled(*Level().ObjectSpace.GetStaticModel(), ray.start, ray.dir, range,
        stalker_ff_static_hit, &trace, CDB::detail::RayLimit::Clip);
    if (hits.r_count() < 2)
        return true;

    hits.r_sort();
    if (trace.blocker == range)
        return true;

    // Removing the tail can reorder ties in std::sort. For coincident surfaces, preserve the
    // original multiplication order and threshold crossings by repeating the full static query.
    const auto& sorted = hits.r_results();
    for (size_t i = 1; i < sorted.size() && sorted[i].range <= trace.blocker; ++i)
        if (sorted[i - 1].range == sorted[i].range)
            return false;

    return true;
}

// One ray of the fast pick. Hands the hits over to ray_query_callback in distance order, as RayQuery does, but an
// object gets its precise test only once the walk has reached its bounding sphere: the walk stops at the first living
// creature or opaque thing, and nothing behind it is tested
void stalker_ff_ray(CAI_Stalker* self, const collide::ray_defs& ray, collide::rq_results& static_hits,
    ::detail::stalker::fire::ray_query_param& params, [[maybe_unused]] size_t ray_index)
{
    stalker_ff_context& ctx = stalker_ff;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    auto& pipeline = fire_pipeline::apply;
    auto* plan = pipeline.plan;
    auto* trace = plan && ray_index < 5 && pipeline.bindings.size() == ctx.candidates.size() &&
        !memcmp(&plan->rays[ray_index].direction, &ray.dir, sizeof(ray.dir)) ? &plan->rays[ray_index] : nullptr;
    if (trace)
        ++fire_pipeline::stats.rays;
    auto* exact = SideExactPick::current();
    const bool exactSide = exact && exact->beginSide(ray_index, ray);
#endif
    auto* prepared = ctx.prepared;
    ctx.prepared = nullptr;
    PERF_INC(npc_ff_rays);
#if XR_PERF_METRICS
    if (firePickSample)
        ++firePickSample->rays;
#endif

    // G2b: how far this ray sees objects and the level geometry - up to the cut, or its full length when it crosses
    // the actor's sphere behind the cut
    float range = ray.range;
    if (ctx.apply_cut && ctx.cut < ray.range)
    {
        range = ctx.cut;
        if (ctx.actor_index != u32(-1))
        {
            int quantity;
            float afT[2];
            const Fsphere::ERP_Result result =
                ctx.candidates[ctx.actor_index].sphere.intersect(ray.start, ray.dir, ray.range, quantity, afT);
            if (result == Fsphere::rpOriginOutside && afT[0] < ray.range && afT[0] >= range)
            {
                range = ray.range;
                PERF_INC(npc_ff_cut_full);
            }
        }
    }

    // Keep range intact for the actor exception, candidate spheres and precise object queries below.
    {
        PERF_SCOPE(npc_ff_static);
#if XR_PERF_METRICS
        FirePickPhase profile(&FirePickStats::statics);
#endif
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        const bool useStatic = trace && trace->valid && trace->range == range &&
            ray.flags == CDB::OPT_CULL && params.m_power_threshold >= 0.f;
        if (useStatic)
            ++fire_pipeline::stats.statics;
        if (useStatic && !fire_pipeline::verify())
            static_hits.r_results() = trace->hits.r_results();
        else
#endif
        // A negative threshold lets even zero power through, so there is no safe static cutoff.
        if (ray.flags != CDB::OPT_CULL || params.m_power_threshold < 0.f ||
            !stalker_ff_clipped_hits(*self, ray, range, static_hits))
        {
            const collide::ray_defs static_ray(ray.start, ray.dir, range, ray.flags, collide::rqtStatic);
            Level().ObjectSpace.RayQuery(static_hits, static_ray, nullptr, nullptr, nullptr, self);
        }
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        if (useStatic && fire_pipeline::verify())
        {
            const auto& a = static_hits.r_results();
            const auto& b = trace->hits.r_results();
            if (!std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y)
                    { return x.element == y.element && x.range == y.range && x.O == y.O; }))
                pipeline.mismatch("static");
        }
#endif
    }

    // The candidates the ray crosses: the sphere test of q_ray (ISpatial_q_ray.cpp, ray_walker::walk); with the cut
    // only those it enters before the cut
    if (prepared && (prepared->range != range || ctx.batch.distance != ray.range ||
        memcmp(&ctx.batch.start, &ray.start, sizeof(Fvector)) ||
        memcmp(&prepared->direction, &ray.dir, sizeof(Fvector))))
    {
        ++ohStats.rejected;
        prepared = nullptr;
    }
    {
#if XR_PERF_METRICS
        FirePickPhase profile(&FirePickStats::order);
#endif
        u32 skipped = 0;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        if (trace)
            pipeline.order(ctx.candidates, ray, u32(ray_index), range, ctx.entries, skipped);
        else
#endif
        if (prepared && !ctx.shadow)
        {
            skipped = prepared->skipped;
            ctx.entries.swap(prepared->entries);
            ++ohStats.used;
        }
        else
        {
            ObjectHandlerBatch::gather(ctx.candidates, ray.start, ray.dir, ray.range, range, ctx.entries, skipped);
            if (prepared)
            {
                ++ohStats.used;
                const auto equalEntry = [](const stalker_ff_entry& a, const stalker_ff_entry& b)
                {
                    return a.index == b.index && a.t == b.t;
                };
                if (skipped != prepared->skipped ||
                    !std::equal(ctx.entries.begin(), ctx.entries.end(), prepared->entries.begin(), prepared->entries.end(),
                        equalEntry))
                {
                    ++ohStats.errors;
                    Msg("! [oh_batch] mismatch frame=%u npc=%u", Device.dwFrame, self->ID());
                }
            }
        }
        PERF_ADD(npc_ff_cut_skipped, skipped);
    }

    ctx.pending.clear();
    const u32 static_count = u32(static_hits.r_count());
    const u32 entry_count = u32(ctx.entries.size());
    u32 static_next = 0, entry_next = 0, pending_next = 0;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    const bool recordGeometry = WeaponRayGeometry::Enabled() &&
        xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler;
    auto* geometry = recordGeometry ? &WeaponRayGeometry::Get() : nullptr;
    const auto earlyGeometry = geometry ? geometry->find(self->ID(), ray, ray_index) :
        WeaponRayGeometry::Prepared{};
    std::optional<PreparedSkeletonRay> skeletonBatch;
    if (!exact && !earlyGeometry.shooter && PreparedSkeletonRay::Enabled() && TaskScheduler && entry_count >= 24 &&
        xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler)
    {
        const float firstHit = static_count ? (*static_hits.r_get())[0].range : flt_max;
        skeletonBatch.emplace(ctx, ray, PreparedSkeletonRay::Shadow(), firstHit);
    }
#endif
    for (;;)
    {
        const float t_static = static_next < static_count ? (*static_hits.r_get())[static_next].range : flt_max;
        const float t_pending = pending_next < ctx.pending.size() ? ctx.pending[pending_next].range : flt_max;
        const float t_hit = _min(t_static, t_pending);
        if (entry_next < entry_count && ctx.entries[entry_next].t <= t_hit)
        {
            // The walk got to this object: its precise test with the same ray, as RayQuery runs it
            const u32 candidateIndex = ctx.entries[entry_next].index;
            ICollisionForm* cform = ctx.candidates[candidateIndex].cform;
            // G2: precise tests of objects behind the cut (the enemy distance + npc_ff_pick_cut_behind) - the actor's
            // full-length rays
            PERF_ADD_IF(ctx.entries[entry_next].t + stalker_ff_order_margin >= ctx.cut, npc_ff_precise_behind, 1);
            ++entry_next;
            PERF_INC(npc_ff_precise_rays);
            {
#if XR_PERF_METRICS
                FirePickPhase profile(&FirePickStats::exact);
#endif
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
                if (geometry)
                    geometry->record(self->ID(), *cform);
                if ((!trace || !pipeline.consume(candidateIndex, u32(ray_index), cform, ray, ctx.object_hits)) &&
                    (!exactSide || !exact->consume(candidateIndex, cform, ray_index - 1, ray, ctx.object_hits)) &&
                    (!geometry || !geometry->consume(earlyGeometry, cform, ray, ctx.object_hits)) &&
                    (!skeletonBatch || !skeletonBatch->consume(entry_next - 1, cform, ctx.object_hits)))
#endif
                    Level().ObjectSpace.RayQuery(ctx.object_hits, cform, ray);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
                if (trace)
                    pipeline.record(candidateIndex, cform, ray);
                if (exact && !ray_index)
                    exact->capture(candidateIndex, cform, ray);
#endif
            }
#if XR_PERF_METRICS
            if (firePickSample)
            {
                ++firePickSample->precise;
                firePickSample->preciseHits += !ctx.object_hits.r_results().empty();
            }
#endif
            for (const collide::rq_result& hit : *ctx.object_hits.r_get())
            {
                const auto where = std::upper_bound(ctx.pending.begin() + pending_next, ctx.pending.end(), hit.range,
                    [](float range, const collide::rq_result& r) { return range < r.range; });
                ctx.pending.insert(where, hit);
            }
            continue;
        }
        if (static_next >= static_count && pending_next >= ctx.pending.size())
            break;

        collide::rq_result hit =
            t_pending < t_static ? ctx.pending[pending_next++] : (*static_hits.r_get())[static_next++];
        if (!::detail::stalker::fire::ray_query_callback(hit, &params))
            break;
    }
}
} // namespace

void CAI_Stalker::can_kill_entity(
    const Fvector& position, const Fvector& direction, float distance, collide::rq_results& rq_storage, size_t ray_index)
{
    using namespace ::detail::stalker::fire;

    VERIFY(!fis_zero(direction.square_magnitude()));

    collide::ray_defs ray_defs(position, direction, distance, CDB::OPT_CULL, collide::rqtBoth);
    VERIFY(!fis_zero(ray_defs.dir.square_magnitude()));

    ray_query_param params(this, memory().visual().transparency_threshold(), distance);

    // 22-game-thread.md, step 1b: the fast pick, over the candidates update_can_kill_info gathered
    stalker_ff_ray(this, ray_defs, rq_storage, params, ray_index);
    m_can_kill_enemy = m_can_kill_enemy || params.m_can_kill_enemy;
    m_can_kill_member = m_can_kill_member || params.m_can_kill_member;
    m_pick_distance = _max(m_pick_distance, params.m_pick_distance);
}

#if XR_PERF_METRICS
namespace
{
constexpr size_t AimChunk = 32;
struct AimJob
{
    Fvector input;
    Fvector rays[4];
    u16 id;
};
struct AimChunkState
{
    Task* task{};
    size_t executor{};
    std::atomic<bool> ready{false};
};
struct AimSequence
{
    xr_vector<AimJob> jobs;
    u32 index[65536]{};
    AimChunkState chunks[65536 / AimChunk];
    u32 frame{}, frames{}, scheduled{}, remote{}, accepted{}, fallback{}, errors{};
    bool active{};
    bool shadow = strstr(Core.Params, "-pseq_shadow") != nullptr;
    bool enabled = shadow || strstr(Core.Params, "-pseq_batch") != nullptr;
};
AimSequence& aim_sequence()
{
    static AimSequence state;
    return state;
}

void begin_aim_sequence()
{
    ZoneScopedN("ProcessParallelSequence/aim_launch");
    auto& seq = aim_sequence();
    if (!TaskScheduler || seq.frame != Device.dwFrame || seq.jobs.empty())
        return;
    seq.active = true;
    for (size_t first = 0; first < seq.jobs.size(); first += AimChunk)
    {
        auto* chunk = &seq.chunks[first / AimChunk];
        chunk->ready.store(false, std::memory_order_relaxed);
        auto* inputs = seq.jobs.data() + first;
        const size_t count = _min(AimChunk, seq.jobs.size() - first);
        chunk->task = &TaskScheduler->AddTask([inputs, count, chunk]
        {
            ZoneScopedN("ProcessParallelSequence/aim_worker");
            chunk->executor = TaskManager::GetCurrentWorkerID();
            for (size_t i = 0; i < count; ++i)
            {
                auto& job = inputs[i];
                float yaw, pitch;
                job.input.getHP(yaw, pitch);
                const float angle = PI_DIV_8 * .125f;
                job.rays[0].setHP(yaw, pitch - angle);
                job.rays[1].setHP(yaw, pitch + angle);
                job.rays[2].setHP(yaw - angle, pitch);
                job.rays[3].setHP(yaw + angle, pitch);
            }
            chunk->ready.store(true, std::memory_order_release);
        });
    }
}

void end_aim_sequence()
{
    ZoneScopedN("ProcessParallelSequence/aim_join");
    auto& seq = aim_sequence();
    if (!seq.active)
        return;
    for (size_t i = 0; i < seq.jobs.size(); i += AimChunk)
    {
        auto& chunk = seq.chunks[i / AimChunk];
        TaskScheduler->Wait(*chunk.task);
        ++seq.scheduled;
        seq.remote += chunk.executor != TaskManager::GetCurrentWorkerID();
    }
    seq.active = false;
    if (++seq.frames == 64 || seq.errors)
    {
        Msg("* [pseq_aim] frames=%u tasks=%u remote=%u used=%u fallback=%u errors=%u",
            seq.frames, seq.scheduled, seq.remote, seq.accepted, seq.fallback, seq.errors);
        seq.frames = seq.scheduled = seq.remote = seq.accepted = seq.fallback = seq.errors = 0;
    }
}
}

// Only the immutable direction is sampled during UpdateCL. No object escapes to a worker.
void QueueObjectHandlerAim(u16 id, const Fvector& direction)
{
    auto& seq = aim_sequence();
    if (!seq.enabled || seq.active)
        return;
    if (seq.frame != Device.dwFrame)
    {
        seq.frame = Device.dwFrame;
        seq.jobs.clear();
    }
    if (seq.jobs.size() >= 65536 || !_valid(direction) || fis_zero(direction.square_magnitude()))
        return;
    seq.index[id] = u32(seq.jobs.size());
    seq.jobs.push_back({ direction, {}, id });
}

void ScheduleObjectHandlerAims()
{
    auto& seq = aim_sequence();
    if (!seq.enabled || seq.frame != Device.dwFrame || seq.jobs.size() < AimChunk)
        return;
    // The existing swap keeps these bookends and the original delegate order together.
    Device.seqParallel.insert(Device.seqParallel.begin(), fastdelegate::FastDelegate0<>(&begin_aim_sequence));
    Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(&end_aim_sequence));
}
#endif

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
void ScheduleObjectHandlerGeometry()
{
    if (EarlyFireCandidates::Enabled() && EarlyFireCandidates::Get().scheduled())
    {
        Device.seqParallel.insert(Device.seqParallel.begin(),
            fastdelegate::FastDelegate0<>(+[] { EarlyFireCandidates::Get().begin(); }));
        Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(+[] { EarlyFireCandidates::Get().end(); }));
    }
    if (!WeaponRayGeometry::Enabled() || !WeaponRayGeometry::Get().scheduled())
        return;
    Device.seqParallel.insert(Device.seqParallel.begin(),
        fastdelegate::FastDelegate0<>(+[] { WeaponRayGeometry::Get().begin(); }));
    Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(+[] { WeaponRayGeometry::Get().end(); }));
}
#endif

void CAI_Stalker::can_kill_entity_from(const Fvector& position, Fvector direction, float distance)
{
    m_pick_distance = 0.f;
    rq_storage.r_clear();
    auto& ctx = stalker_ff;
    auto& batch = ctx.batch;
    ObjectHandlerJoin join{batch};
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (WeaponRayGeometry::Enabled() && xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler)
        WeaponRayGeometry::Get().start_recording(ID());
    const PreparedSkeletonRay::PickScope skeletonPick(ctx.candidates.size());
    std::optional<SideExactPick> exactPick;
    if (SideExactPick::enabled() && !SideExactPick::current() && TaskScheduler && TaskScheduler->GetPoolWorkersCount() &&
        !WeaponRayGeometry::Enabled() && !PreparedSkeletonRay::Enabled() &&
        xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler)
        exactPick.emplace(position, direction, distance, ctx.candidates.size());
    static const bool split = strstr(Core.Params, "-oh_split") != nullptr;
    static const bool shadow = strstr(Core.Params, "-oh_shadow") != nullptr ||
        strstr(Core.Params, "-oh_split_shadow") != nullptr;
    static const bool enabled = split || shadow || strstr(Core.Params, "-oh_batch") != nullptr;
    if (enabled && TaskScheduler && ctx.candidates.size() >= 128 &&
        xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler)
    {
        ZoneScopedN("ObjectHandlerBatch/snapshot");
        ctx.shadow = shadow;
        batch.start = position;
        batch.distance = distance;
        batch.limit = ctx.apply_cut ? ctx.cut : distance;
        batch.actor = ctx.actor_index;
        float y, p;
        direction.getHP(y, p);
        const float angle = PI_DIV_8 * .125f;
        batch.rays[0].direction.setHP(y, p - angle);
        batch.rays[1].direction.setHP(y, p + angle);
        batch.rays[2].direction.setHP(y - angle, p);
        batch.rays[3].direction.setHP(y + angle, p);
        // Candidates are immutable until the join guard drains this task on every exit.
        // Workers only access the sphere values.
        batch.split = split;
        batch.workerRays = 0;
        if (split)
            batch.progress.store(0, std::memory_order_relaxed);
        batch.fpControl = _mm_getcsr() & 0xffc0u;
        join.task = &TaskScheduler->AddTask([work = &batch, candidates = &ctx.candidates]
        {
            work->compute(*candidates);
        });
    }
#endif
    // The central ray and all weapon decisions stay on the original thread.
    can_kill_entity(position, direction, distance, rq_storage, 0);
    if (join.task && !batch.split)
        join.wait();
    if (m_can_kill_member && m_can_kill_enemy)
        return;

    const Fvector* predicted = nullptr;
    bool compareAim = false;
#if XR_PERF_METRICS
    auto& seq = aim_sequence();
    if (seq.active && xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler)
    {
        const size_t slot = seq.index[ID()];
        if (slot < seq.jobs.size() && seq.jobs[slot].id == ID() &&
            seq.chunks[slot / AimChunk].ready.load(std::memory_order_acquire) &&
            !memcmp(&seq.jobs[slot].input, &direction, sizeof(Fvector)))
        {
            predicted = seq.jobs[slot].rays;
            compareAim = seq.shadow;
            ++seq.accepted;
        }
        else
            ++seq.fallback;
    }
#endif
    float yaw = 0.f, pitch = 0.f;
    const float safety_fire_angle = PI_DIV_8 * .125f;
    if (!predicted || compareAim)
        direction.getHP(yaw, pitch);
    auto side = [&](size_t index, float y, float p)
    {
        if (predicted && !compareAim)
            direction = predicted[index];
        else
        {
            direction.setHP(y, p);
#if XR_PERF_METRICS
            if (predicted && memcmp(&direction, &predicted[index], sizeof(Fvector)))
                ++seq.errors;
#endif
        }
    };

    side(0, yaw, pitch - safety_fire_angle);
    ctx.prepared = join.take(0);
    can_kill_entity(position, direction, distance, rq_storage, 1);
    if (m_can_kill_member && m_can_kill_enemy)
        return;

    side(1, yaw, pitch + safety_fire_angle);
    ctx.prepared = join.take(1);
    can_kill_entity(position, direction, distance, rq_storage, 2);
    if (m_can_kill_member)
        return;

    bool can_kill_enemy = m_can_kill_enemy;

    side(2, yaw - safety_fire_angle, pitch);
    ctx.prepared = join.take(2);
    can_kill_entity(position, direction, distance, rq_storage, 3);
    m_can_kill_enemy = can_kill_enemy;
    if (m_can_kill_member)
        return;

    side(3, yaw + safety_fire_angle, pitch);
    ctx.prepared = join.take(3);
    can_kill_entity(position, direction, distance, rq_storage, 4);
    m_can_kill_enemy = can_kill_enemy;
}

IC float CAI_Stalker::start_pick_distance() const
{
    float result = 150.f;
    if (!memory().enemy().selected())
        return (result);

    return (_max(result, memory().enemy().selected()->Position().distance_to(Position()) + 1.f));
}

static float fire_pick_cut(const CEntityAlive* enemy, const Fvector& position, const Fvector& direction)
{
    float cut = flt_max;
    if (enemy)
    {
        Fvector aim = direction;
        aim.normalize_safe();
        Fvector center;
        enemy->Center(center);
        Fvector to_enemy;
        to_enemy.sub(center, position);
        const float along = to_enemy.dotproduct(aim);
        const float reach = enemy->Radius() + _max(0.f, along) * std::tan(stalker_ff_cone_angle);
        if (along > 0.f && to_enemy.square_magnitude() - _sqr(along) <= _sqr(reach))
            cut = position.distance_to(enemy->Position()) + float(npc_ff_pick_cut_behind);
    }
    return cut;
}

#if XR_PERF_METRICS
// Diagnostics only. The main thread owns registration until the frame kick.
// The game thread then owns the counters until the normal game join.
namespace
{
struct DepRay
{
    Fvector origin{}, direction{};
    float range{}, cut{};

    bool same(const DepRay& other) const
    {
        return !std::memcmp(&origin, &other.origin, sizeof(origin)) &&
            !std::memcmp(&direction, &other.direction, sizeof(direction)) &&
            range == other.range && cut == other.cut;
    }
};

struct DepInputs
{
    const CEntityAlive* enemy{};
    const CInventoryItem* item{};
    Fvector position{}, target{};
    u32 active{}, next{}, modified{}, state{}, nextState{}, ammo{}, pending{};
    u32 goal{}, goalValue{}, solution{}, first{}, action{}, brain{}, stance{}, movement{};
    u32 cache[5]{};
    bool valid{}, weapon{};
    DepRay ray{};

    u32 changes(const DepInputs& at) const
    {
        if (!valid || !at.valid)
            return 1;
        u32 diff = 0;
        if (enemy != at.enemy || std::memcmp(&target, &at.target, sizeof(target)))
            diff |= 2;
        if (item != at.item || active != at.active || next != at.next || modified != at.modified ||
            weapon != at.weapon || state != at.state || nextState != at.nextState || ammo != at.ammo || pending != at.pending)
            diff |= 4;
        if (goal != at.goal || goalValue != at.goalValue || solution != at.solution || first != at.first ||
            action != at.action || brain != at.brain)
            diff |= 8;
        if (stance != at.stance || movement != at.movement ||
            std::memcmp(&position, &at.position, sizeof(position)) || !ray.same(at.ray))
            diff |= 16;
        if (std::memcmp(cache, at.cache, sizeof(cache)))
            diff |= 32;
        return diff;
    }
};

struct DepEntry
{
    CAI_Stalker* owner{};
    u16 id{};
    bool visited{};
    u32 slot{u32(-1)};
    DepInputs stage[3]{};
};

struct DepTotals
{
    u32 same{}, changed[6]{}, matched{}, strict{};
    u64 sameTime{}, matchedTime{}, strictTime{}, capture{}, end{};
};

using DepCache = void (*)(CAI_Stalker&, u32*);
struct DepFrame
{
    xr_vector<DepEntry> entries;
    DepCache readCache{};
    DepTotals stage[3]{};
    u32 frame{}, registered{}, called{}, missing{}, picks{}, phases{};
    u64 total{}, pickTime{}, ready{}, prepass{}, probe{};
    bool sampled{};

    void read(CAI_Stalker& npc, DepInputs& d)
    {
        if (npc.getDestroy() || !npc.g_Alive() || mutant_evolution::controlled_stalker(npc))
            return;
        auto& plan = npc.CObjectHandler::planner();
        if (!plan.initialized())
            return;
        d.position = npc.Position();
        d.enemy = npc.memory().enemy().selected();
        if (d.enemy)
            d.target = d.enemy->Position();
        auto& inv = npc.inventory();
        d.item = inv.ActiveItem();
        d.active = inv.GetActiveSlot();
        d.next = inv.GetNextActiveSlot();
        d.modified = inv.ModifyFrame();
        d.stance = u32(npc.movement().body_state());
        d.movement = u32(npc.movement().movement_type());
        if (auto* w = smart_cast<CWeapon*>(inv.ActiveItem()))
        {
            d.weapon = true;
            d.state = w->GetState();
            d.nextState = w->GetNextState();
            d.ammo = u32(w->GetAmmoElapsed());
            d.pending = w->IsPending();
            // The missile branch updates throw parameters. Never call it in a probe.
            if (d.stance != eBodyStateCrouch && d.stance != eBodyStateStand)
                return;
            npc.CAI_Stalker::g_fireParams(nullptr, d.ray.origin, d.ray.direction);
            d.ray.range = npc.start_pick_distance();
            d.ray.cut = fire_pick_cut(d.enemy, d.ray.origin, d.ray.direction);
        }
        else if (d.item)
            return;
        const auto& goal = plan.target_state().conditions();
        if (goal.size() != 1)
            return;
        d.goal = goal.front().condition();
        d.goalValue = goal.front().value();
        d.action = plan.current_action_id();
        d.solution = u32(plan.solution().size());
        if (d.solution)
            d.first = plan.solution().front();
        d.brain = npc.brain().initialized() ? npc.brain().current_action_id() : u32(-1);
        readCache(npc, d.cache);
        d.valid = true;
    }
};
DepFrame deps;
u32 depIndex[65536]{};
thread_local struct DepCall
{
    CAI_Stalker* owner{};
    DepEntry* entry{};
    u32 diff[3]{};
    u64 begin{}, timing{};
} depCall;

bool depEnabled()
{
    static const bool enabled = strstr(Core.Params, "-oh_deps") != nullptr;
    return enabled;
}

#if defined(XR_ARCHITECTURE_X64)
// The owner collects only stalkers that queued ObjectHandler and made a
// full pick recently. Refresh the actual aim after the last UpdateCL.
class RecentFire
{
    static constexpr u32 lanes = 4;
    struct Shooter
    {
        u16 id;
        CAI_Stalker* owner;
        bool due;
    };
    struct Job
    {
        Shooter shooter;
        const CInventoryItem* item;
        const CEntityAlive* enemy;
        DepRay ray;
        ISpatial_DB::FireConeResult result;
        std::unique_ptr<fire_pipeline::Plan> plan;
        const ISpatial* self{};
    };
    struct Direct
    {
        static constexpr u32 workers = 6;
        struct Output
        {
            std::deque<fire_pipeline::Pose> poses;
            std::atomic<fire_pipeline::Pose*> completed{};
            std::atomic<u32> probes{}, claimed{};
        };
        Output results[workers];
        u32 ends[lanes]{};
        std::atomic<bool> closing{};
    };
    struct Inputs
    {
        std::unique_ptr<Direct> direct;
        std::shared_ptr<fire_pipeline::World> world;
        fire_pipeline::Stream stream;
    };
    struct Batch
    {
        ISpatial_DB::FireConeTree tree;
        xr_vector<Job> jobs;
        std::unique_ptr<Inputs> inputs;
        std::atomic<u32> completed[lanes]{};
        std::atomic<bool> stop{false};
        unsigned fp{};
    };

    std::shared_ptr<fire_pipeline::World> world;
    xr_vector<Shooter> recent;
    std::array<u32, 65536> slots{};
    std::shared_ptr<Batch> batch;
    u32 frame{};
    bool collecting{};
    struct Stats
    {
        u32 frames{}, listed{}, queued{}, queries{}, absent{}, stale{}, late{}, ready{}, reused{}, compared{}, errors{};
        u64 inputs{}, snapshot{}, submit{}, validate{}, retire{};
    } stats;

public:
    static bool verify()
    {
        static const bool enabled = fire_pipeline::verify() || strstr(Core.Params, "-oh_recent_verify") != nullptr;
        return enabled;
    }

    static bool enabled()
    {
        static const bool on = (verify() || fire_pipeline::enabled() || strstr(Core.Params, "-oh_recent_batch") != nullptr) &&
            !EarlyFireCandidates::Enabled() && !depEnabled();
        return on;
    }

    static RecentFire& get()
    {
        static RecentFire instance;
        return instance;
    }

    void close()
    {
        if (fire_pipeline::buildPoses())
            xray::ray_poses::finish();
        if (batch)
            batch->stop.store(true, std::memory_order_relaxed);
        if (world)
        {
            std::unique_lock lock(world->gate);
            world->closed = true;
        }
        world.reset();
    }

    std::shared_ptr<const ISpatial_DB::FireConeTree> previousTree() const
    {
        if (!world || !batch || frame + 1 != Device.dwFrame || batch->tree.branches.empty())
            return {};
        return {batch, &batch->tree};
    }

    // Only the owner accesses the index. The previous game thread has joined.
    void reset()
    {
        const u64 start = xray::perf::Ticks();
        if (batch)
        {
            batch->stop.store(true, std::memory_order_relaxed);
            batch.reset();
        }
        for (const auto& entry : recent)
            slots[entry.id] = 0;
        recent.clear();
        frame = Device.dwFrame;
        collecting = !Device.Paused();
        if (collecting && fire_pipeline::buildPoses() && fire_pipeline::enabled() && TaskScheduler &&
            xray::ray_poses::trial(frame) != 1)
            xray::ray_poses::begin(frame);
        stats.retire += xray::perf::Ticks() - start;
        if (stats.frames >= 64 || stats.errors || fire_pipeline::stats.errors)
        {
            static const bool report = Spatial::reportFirePipeline(Core.Params);
            if (!report && !stats.errors && !fire_pipeline::stats.errors)
            {
                stats = {};
                fire_pipeline::stats = {};
                return;
            }
            if (fire_pipeline::enabled())
                fire_pipeline::stats.flush();
            const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
            Msg("* [oh_recent] verify=%u frames=%u listed=%u queued=%u queries=%u absent=%u stale=%u late=%u "
                "ready=%u reused=%u compared=%u errors=%u inputs_us=%.3f snapshot_us=%.3f submit_us=%.3f "
                "validate_us=%.3f retire_us=%.3f", u32(verify()), stats.frames, stats.listed, stats.queued,
                stats.queries, stats.absent, stats.stale, stats.late, stats.ready, stats.reused, stats.compared,
                stats.errors, us(stats.inputs), us(stats.snapshot), us(stats.submit), us(stats.validate), us(stats.retire));
            stats = {};
        }
    }

    void captureReady(u32 index) const
    {
        auto& stream = batch->inputs->stream;
        auto& slot = stream.slots[index];
        auto* requests = slot.requests.load(std::memory_order_acquire);
        if (!requests || !requests->next || slot.pose.load(std::memory_order_relaxed))
            return;
        const auto* key = batch->tree.handles[index];
        const auto& hint = fire_pipeline::poseHint(key);
        if (hint.key != key)
            return;
        auto* owner = Level().Objects.net_Find(hint.id);
        if (!owner || owner != key || owner->getDestroy())
            return;
        auto* form = smart_cast<CCF_Skeleton*>(owner->GetCForm());
        if (!form)
            return;
        auto& totals = fire_pipeline::stats;
        const auto& plan = *requests->plan;
        for (u32 n = 0; n < 5; ++n)
        {
            const auto& r = plan.rays[n];
            if (requests->enter[n] >= r.range)
                continue;
            const collide::ray_defs ray(plan.origin, r.direction, plan.length, CDB::OPT_CULL, collide::rqtBoth);
            CCF_Skeleton::RaySnapshot shape;
            ++totals.probes;
            if (form->TryCaptureRay(ray, shape))
            {
                stream.enqueue(slot, form, std::move(shape), requests, true);
                ++totals.poses;
                ++totals.captured;
            }
            break;
        }
    }

    static void intersectBuilt(const Batch& work, u64 token, u32 worker)
    {
        ZoneScopedN("ObjectHandler/BuildState_intersections");
        if (xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker ||
            (_mm_getcsr() & 0xffc0u) != work.fp)
            return;
        auto& direct = *work.inputs->direct;
        auto& output = direct.results[worker];
        // Each firstSlots entry is unique. Split even the largest shooter's
        // list across workers. Only read the plans published before submission.
        for (u32 lane = 0; lane < lanes; ++lane)
        {
            for (u32 i = lane; i < direct.ends[lane]; i += lanes)
            {
                const auto& indices = work.jobs[i].plan->firstSlots;
                for (size_t j = (worker + i) % Direct::workers; j < indices.size(); j += Direct::workers)
                {
                    if (direct.closing.load(std::memory_order_relaxed) || work.stop.load(std::memory_order_relaxed))
                        return;
                    const u32 index = indices[j];
                    auto& slot = work.inputs->stream.slots[index];
                    auto* requests = slot.requests.load(std::memory_order_acquire);
                    if (!requests || !requests->next)
                        continue;
                    output.probes.fetch_add(1, std::memory_order_relaxed);
                    const auto* key = work.tree.handles[index];
                    CCF_Skeleton::RaySnapshot shape;
                    auto* form = xray::ray_poses::take(token, reinterpret_cast<uintptr_t>(key), shape);
                    if (!form)
                        continue;

                    auto& pose = output.poses.emplace_back();
                    pose.form = form;
                    pose.shape = std::move(shape);
                    pose.early = true;
                    pose.ownerKey = key;
                    pose.requests = requests;
                    fire_pipeline::Pose* expected = nullptr;
                    if (!slot.pose.compare_exchange_strong(expected, &pose, std::memory_order_release,
                            std::memory_order_relaxed))
                        continue;
                    output.claimed.fetch_add(1, std::memory_order_relaxed);
                    pose.run();
                    pose.next = output.completed.load(std::memory_order_relaxed);
                    output.completed.store(&pose, std::memory_order_release);
                }
            }
        }
    }

    void builtOverlap(u32 stage, u64 token) const
    {
        auto& direct = batch->inputs->direct;
        auto& totals = fire_pipeline::stats;
        if (stage == 1 && token && !direct)
        {
            ZoneScopedN("ObjectHandler/submit_built_poses");
            const auto start = xray::perf::Ticks();
            direct = std::make_unique<Direct>();
            for (u32 lane = 0; lane < lanes; ++lane)
                direct->ends[lane] = batch->completed[lane].load(std::memory_order_acquire);
            for (u32 worker = 0; worker < Direct::workers; ++worker)
                TaskScheduler->AddTask([work = batch, token, worker] { intersectBuilt(*work, token, worker); });
            totals.begin = xray::perf::Ticks();
            totals.capture += totals.begin - start;
        }
        else if (stage == 2 && direct && totals.begin)
        {
            const auto end = xray::perf::Ticks();
            direct->closing.store(true, std::memory_order_relaxed);
            for (auto& output : direct->results)
            {
                // Don't touch the deque while its producer may still append.
                for (const auto* p = output.completed.load(std::memory_order_acquire); p; p = p->next)
                {
                    if (p->ended > end)
                        continue;
                    ++totals.readyPoses;
                    totals.tests += p->tests;
                    const auto from = std::max(totals.begin, p->started);
                    if (p->ended > from)
                        totals.poseOverlap += p->ended - from;
                }
                const u32 claimed = output.claimed.load(std::memory_order_relaxed);
                totals.captured += claimed;
                totals.poses += claimed;
                totals.probes += output.probes.load(std::memory_order_relaxed);
            }
            totals.begin = 0;
        }
    }

    void overlap(u32 stage) const
    {
        if (!Device.IsGameRenderOverlapFrame() || !TaskScheduler)
            return;
        auto& totals = fire_pipeline::stats;
        if (stage == 1)
        {
            ZoneScopedN("ObjectHandler/before_NonRT");
            const auto start = xray::perf::Ticks();
            for (u32 lane = 0; lane < lanes && lane < batch->jobs.size(); ++lane)
            {
                // Only use fully published plans. Never wait for UpdateCL jobs.
                const u32 end = batch->completed[lane].load(std::memory_order_acquire);
                if (!end)
                    continue;
                totals.launched += (end - 1 - lane) / lanes + 1;
                ++totals.tasks;
                TaskScheduler->AddTask([work = batch, lane, end]
                {
                    ZoneScopedN("ObjectHandler/sort_during_NonRT");
                    if (xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker ||
                        (_mm_getcsr() & 0xffc0u) != work->fp)
                        return;
                    for (u32 i = lane; i < end && !work->stop.load(std::memory_order_relaxed); i += lanes)
                    {
                        const auto& job = work->jobs[i];
                        job.plan->sort(job.self);
                    }
                });
            }
            const auto posted = xray::perf::Ticks();
            totals.submit += posted - start;
            for (u32 lane = 0; lane < lanes; ++lane)
            {
                const u32 end = batch->completed[lane].load(std::memory_order_acquire);
                for (u32 i = lane; i < end; i += lanes)
                    for (u32 slot : batch->jobs[i].plan->firstSlots)
                        captureReady(slot);
            }
            batch->inputs->stream.submit();
            totals.begin = xray::perf::Ticks();
            totals.capture += totals.begin - posted;
        }
        else if (stage == 2 && totals.begin)
        {
            const auto now = xray::perf::Ticks();
            for (u32 lane = 0; lane < lanes; ++lane)
            {
                const u32 end = batch->completed[lane].load(std::memory_order_acquire);
                for (u32 i = lane; i < end; i += lanes)
                {
                    const auto& plan = *batch->jobs[i].plan;
                    if (!plan.ordered.load(std::memory_order_acquire))
                        continue;
                    ++totals.done;
                    totals.worker += plan.ended - plan.started;
                    if (plan.ended <= now)
                        ++totals.byNonRT;
                    const u64 from = std::max(totals.begin, plan.started);
                    const u64 to = std::min(now, plan.ended);
                    if (to > from)
                        totals.overlap += to - from;
                }
            }
            for (const auto& pose : batch->inputs->stream.poses)
            {
                if (!pose.early || !pose.ready.load(std::memory_order_acquire) || pose.ended > now)
                    continue;
                ++totals.readyPoses;
                totals.tests += pose.tests;
                const auto from = std::max(totals.begin, pose.started);
                if (pose.ended > from)
                    totals.poseOverlap += pose.ended - from;
            }
            totals.begin = 0;
        }
    }

    void checkpoint(u32 stage) const
    {
        u64 token = 0;
        if (stage == 1 && fire_pipeline::buildPoses())
        {
            const auto report = xray::ray_poses::finish();
            auto& totals = fire_pipeline::stats;
            totals.published += report.published;
            totals.collisions += report.collisions;
            totals.busy += report.busy;
            totals.fast += report.fast;
            totals.full += report.fallback;
            totals.failures += report.errors;
            totals.copyTicks += report.ticks;
            if (u32(report.token) == Device.dwFrame)
                token = report.token;
        }
        if (!batch || !batch->inputs || frame != Device.dwFrame)
            return;
        u32 ready = 0;
        for (u32 lane = 0; lane < lanes; ++lane)
        {
            const u32 end = batch->completed[lane].load(std::memory_order_acquire);
            if (end)
                ready += (end - 1 - lane) / lanes + 1;
        }
        if (fire_pipeline::buildPoses() && TaskScheduler && Device.IsGameRenderOverlapFrame())
            builtOverlap(stage, token);
        else if (fire_pipeline::overlapNonRT())
            overlap(stage);
        auto& pipeline = fire_pipeline::stats;
        if (stage == 1)
            pipeline.atLogic += ready;
        else if (stage == 2)
            pipeline.atNonRT += ready;
        else if (stage == 3)
            pipeline.atSequence += ready;
    }

    void remember(CAI_Stalker& npc, bool due)
    {
        if (collecting && frame == Device.dwFrame)
            recent.push_back({npc.ID(), &npc, due});
    }

    void drop(CAI_Stalker& npc)
    {
        slots[npc.ID()] = 0;
        if (collecting)
            for (auto& shooter : recent)
                if (shooter.owner == &npc)
                    shooter.owner = nullptr;
    }

    void launch()
    {
        if (!collecting || frame != Device.dwFrame)
            return;
        collecting = false;
        if (recent.empty() || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount())
            return;
        ZoneScopedN("ObjectHandler/after_UpdateCL");
        const auto start = xray::perf::Ticks();
        ++stats.frames;
        stats.listed += u32(recent.size());
        auto work = std::make_shared<Batch>();
        work->fp = _mm_getcsr() & 0xffc0u;
        work->jobs.reserve(recent.size());
        for (const auto& shooter : recent)
        {
            auto* npc = shooter.owner;
            if (!npc || slots[shooter.id] || Level().Objects.net_Find(shooter.id) != npc ||
                npc->getDestroy() || !npc->g_Alive() || mutant_evolution::controlled_stalker(*npc))
                continue;
            auto* item = npc->inventory().ActiveItem();
            if (!smart_cast<CWeapon*>(item))
                continue; // never speculate through the mutating missile branch
            const auto stance = npc->movement().body_state();
            if (stance != eBodyStateCrouch && stance != eBodyStateStand)
                continue;
            DepRay ray;
            npc->CAI_Stalker::g_fireParams(nullptr, ray.origin, ray.direction);
            if (!_valid(ray.origin) || !_valid(ray.direction) || fis_zero(ray.direction.square_magnitude()))
                continue;
            const auto* enemy = npc->memory().enemy().selected();
            ray.range = npc->start_pick_distance();
            ray.cut = fire_pick_cut(enemy, ray.origin, ray.direction);
            work->jobs.push_back({shooter, item, enemy, ray, {}, {}, npc});
            if (fire_pipeline::buildPoses() && shooter.due)
                ++fire_pipeline::stats.due;
            slots[shooter.id] = u32(work->jobs.size());
        }
        if (fire_pipeline::enabled() && !work->jobs.empty())
        {
            if (!world)
            {
                world = std::make_shared<fire_pipeline::World>();
                world->level = Level().ObjectSpace.GetStaticModel();
                world->opaque.reserve(GMLib.CountMaterial());
                for (size_t i = 0; i < GMLib.CountMaterial(); ++i)
                {
                    const SGameMtl* mtl = GMLib.GetMaterialByIdx(u16(i));
                    const bool bullet_passable = game_mtl_ray::is_bullet_passable(mtl->Flags.get(), mtl->fShootFactor);
                    world->opaque.push_back(!bullet_passable && mtl->fVisTransparencyFactor == 0.f);
                }
            }
            work->inputs = std::make_unique<Inputs>();
            work->inputs->world = world;
            work->inputs->stream.owner = work;
            work->inputs->stream.stop = &work->stop;
            work->inputs->stream.fp = work->fp;
        }
        const u64 captured = xray::perf::Ticks();
        stats.inputs += captured - start;
        if (work->jobs.empty())
            return;
        stats.queued += u32(work->jobs.size());
        g_pGamePersistent->SpatialSpace.capture_fire_cone_tree(work->tree);
        if (work->inputs)
            work->inputs->stream.slots = std::make_unique<fire_pipeline::Slot[]>(work->tree.items.size());
        const u64 copied = xray::perf::Ticks();
        stats.snapshot += copied - captured;
        batch = work;
        // A late worker retains its own snapshot. No waits, no reuse of result
        // buffers across frames, no dereference of entity pointers by workers.
        for (u32 lane = 0; lane < lanes && lane < work->jobs.size(); ++lane)
        {
            TaskScheduler->AddTask([work, lane]
            {
                ZoneScopedN("ObjectHandler/prepare_cones");
                if (xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker ||
                    (_mm_getcsr() & 0xffc0u) != work->fp)
                    return;
                std::shared_lock<std::shared_mutex> lease;
                if (work->inputs)
                {
                    auto& level = *work->inputs->world;
                    lease = std::shared_lock<std::shared_mutex>(level.gate);
                    if (level.closed)
                        return;
                }
                for (u32 i = lane; i < work->jobs.size() && !work->stop.load(std::memory_order_relaxed); i += lanes)
                {
                    auto& job = work->jobs[i];
                    const auto& r = job.ray;
                    const auto cone = make_fire_cone(r.origin, r.direction, r.range, r.cut);
                    ISpatial_DB::prepare_fire_cone(work->tree, cone, job.result);
                    if (work->inputs)
                    {
                        job.plan = std::make_unique<fire_pipeline::Plan>();
                        job.plan->shooter = job.self;
                        job.plan->due = job.shooter.due;
                        job.plan->prepare(*work->inputs->world, work->inputs->stream, work->tree,
                            job.result, r.origin, r.direction, r.range, r.cut);
                    }
                    work->completed[lane].store(i + 1, std::memory_order_release);
                }
            });
        }
        stats.submit += xray::perf::Ticks() - copied;
    }

    bool query(const CAI_Stalker* npc, const DepRay& ray, const CFrustum& cone, stalker_ff_context& ctx)
    {
        if (collecting || frame != Device.dwFrame)
            return false;
        ++stats.queries;
        const u32 slot = slots[npc->ID()];
        if (!batch || !slot || slot > batch->jobs.size())
        {
            ++stats.absent;
            return false;
        }
        const auto& job = batch->jobs[slot - 1];
        if (job.shooter.owner != npc || job.item != npc->inventory().ActiveItem() ||
            job.enemy != npc->memory().enemy().selected() || !job.ray.same(ray) ||
            (_mm_getcsr() & 0xffc0u) != batch->fp)
        {
            ++stats.stale;
            return false;
        }
        if (batch->completed[(slot - 1) % lanes].load(std::memory_order_acquire) < slot)
        {
            ++stats.late;
            return false;
        }

        // Traverse the current tree. Only matching node masks, handles and
        // bit-identical spheres can reuse classifications. Never emit old handles.
        ZoneScopedN("ObjectHandler_Apply/spatial");
        const u64 start = xray::perf::Ticks();
        SpatialCallerDefault spatial_caller(SpatialQueryCaller::ray);
        ++stats.ready;
        stats.reused += g_pGamePersistent->SpatialSpace.q_prepared_fire_cone(ctx.spatial,
            verify() ? &ctx.referenceSpatial : nullptr, cone, batch->tree, job.result);
        if (verify())
        {
            ++stats.compared;
            if (ctx.spatial != ctx.referenceSpatial)
            {
                ++stats.errors;
                Msg("! [oh_recent] mismatch frame=%u npc=%u", frame, u32(npc->ID()));
            }
            ctx.spatial.swap(ctx.referenceSpatial);
            ctx.referenceSpatial.clear();
        }
        if (job.plan && !job.plan->finished.load(std::memory_order_relaxed))
            fire_pipeline::apply.start(*job.plan, batch->inputs->stream);
        stats.validate += xray::perf::Ticks() - start;
        return true;
    }
};
#endif


#if defined(XR_ARCHITECTURE_X64)
static bool recentQuery(const CAI_Stalker* npc, const Fvector& position, const Fvector& direction,
    float distance, float cut, const CFrustum& cone, stalker_ff_context& ctx)
{
    return RecentFire::enabled() && RecentFire::get().query(npc, {position, direction, distance, cut}, cone, ctx);
}

// The task only sees copied cones and immutable spatial data. No worker
// dereferences an object handle or publishes a result into gameplay.
struct DepBatch
{
    struct Job
    {
        DepRay ray;
        xr_vector<u32> ordered;
        u64 done{};
    };
    static constexpr u32 lanes = 4;
    ISpatial_DB::FireConeTree tree;
    xr_vector<Job> jobs;
    std::atomic<u32> completed[lanes]{};
    std::atomic<bool> stop{false};
    unsigned fp{};
};

struct DepShadow
{
    std::shared_ptr<DepBatch> batch;
    u32 stage{}, requests{}, predicted{}, onTime{}, equal{}, early{}, changed{};
    u64 capture{}, submit{}, query{}, saved{}, before{}, compare{};
};
DepShadow shadowDep;

bool depShadowEnabled()
{
    static const bool enabled = strstr(Core.Params, "-oh_dep_shadow") != nullptr;
    return enabled;
}

void depLaunch(u32 stage)
{
    if (!depShadowEnabled() || stage != (deps.frame / 8) % 3 || !TaskScheduler ||
        !TaskScheduler->GetPoolWorkersCount() || deps.entries.empty())
        return;
    const u64 start = xray::perf::Ticks();
    shadowDep.stage = stage;
    auto work = std::make_shared<DepBatch>();
    shadowDep.batch = work;
    work->fp = _mm_getcsr() & 0xffc0u;
    for (auto& e : deps.entries)
    {
        const auto& d = e.stage[stage];
        if (!d.valid || !d.weapon || !d.cache[1] || Device.dwTimeGlobal - d.cache[1] > 500u ||
            !_valid(d.ray.origin) || !_valid(d.ray.direction) || fis_zero(d.ray.direction.square_magnitude()))
            continue;
        e.slot = u32(work->jobs.size());
        work->jobs.emplace_back().ray = d.ray;
    }
    if (!work->jobs.empty())
        g_pGamePersistent->SpatialSpace.capture_fire_cone_tree(work->tree);
    const u64 captured = xray::perf::Ticks();
    shadowDep.capture = captured - start;
    for (u32 lane = 0; lane < DepBatch::lanes && lane < work->jobs.size(); ++lane)
    {
        TaskScheduler->AddTask([work, lane]
        {
            ZoneScopedN("ObjectHandlerDeps/spatial_worker");
            if (xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker ||
                (_mm_getcsr() & 0xffc0u) != work->fp)
                return;
            ISpatial_DB::FireConeResult scratch;
            for (u32 i = lane; i < work->jobs.size() && !work->stop.load(std::memory_order_relaxed); i += DepBatch::lanes)
            {
                auto& job = work->jobs[i];
                const auto& r = job.ray;
                const auto cone = make_fire_cone(r.origin, r.direction, r.range, r.cut);
                ISpatial_DB::prepare_fire_cone(work->tree, cone, scratch);
                job.ordered.swap(scratch.ordered);
                job.done = xray::perf::Ticks();
                work->completed[lane].store(i + 1, std::memory_order_release);
            }
        });
    }
    shadowDep.submit = xray::perf::Ticks() - captured;
}
#endif

double depUs(u64 ticks) { return xray::perf::TicksToMilliseconds(ticks) * 1000.; }
} // namespace

#if defined(XR_ARCHITECTURE_X64)
namespace
{
static u64 depQueryStart(const CAI_Stalker* owner)
{
    return depCall.owner == owner && shadowDep.batch ? xray::perf::Ticks() : 0;
}

static void depQueryEnd(u64 start, const Fvector& position, const Fvector& direction,
    float distance, float cut, const xr_vector<ISpatial*>& spatial)
{
    const u64 end = xray::perf::Ticks();
    auto& result = shadowDep;
    const auto& work = *result.batch;
    ++result.requests;
    result.query += end - start;
    const u32 i = depCall.entry ? depCall.entry->slot : u32(-1);
    if (i < work.jobs.size() && work.jobs[i].ray.same({position, direction, distance, cut}))
    {
        ++result.predicted;
        if (work.completed[i % DepBatch::lanes].load(std::memory_order_acquire) > i && work.jobs[i].done <= start)
        {
            ++result.onTime;
            const auto& job = work.jobs[i];
            if (std::equal(job.ordered.begin(), job.ordered.end(), spatial.begin(), spatial.end(),
                    [&](u32 slot, const ISpatial* handle) { return work.tree.handles[slot] == handle; }))
            {
                ++result.equal;
                result.saved += end - start;
                if (job.done <= deps.ready)
                {
                    ++result.early;
                    result.before += end - start;
                }
            }
            else
                ++result.changed;
        }
    }
    result.compare += xray::perf::Ticks() - end;
}
} // namespace
#endif

#if defined(XR_ARCHITECTURE_X64)
// The old batch owns immutable arrays. The alias keeps them alive even
// after reset, and cancelled jobs never use the game objects in handles.
struct UpdateNeighbours
{
    static bool enabled()
    {
        static const bool on = Spatial::prepareNeighbours(Core.Params) &&
            fire_pipeline::enabled();
        return on;
    }

    static void begin()
    {
        if (enabled())
            g_pGamePersistent->SpatialSpace.begin_neighbours(RecentFire::get().previousTree());
    }

    static void end(bool closing = false)
    {
        if (enabled())
            g_pGamePersistent->SpatialSpace.end_neighbours(closing);
    }
};

void CloseObjectHandlerPipeline()
{
    UpdateNeighbours::end(true);
    if (fire_pipeline::enabled())
        RecentFire::get().close();
}
#endif

void OhDepFrame()
{
#if defined(XR_ARCHITECTURE_X64)
    UpdateNeighbours::begin();
    if (RecentFire::enabled())
        RecentFire::get().reset();
#endif
    if (!depEnabled())
        return;
    if (deps.sampled && deps.phases == 4 && deps.called)
    {
        Msg("* [oh_dep] frame=%u posted=%u queued=%u calls=%u missing=%u picks=%u total_us=%.3f pick_us=%.3f "
            "probe_us=%.3f vision_us=%.3f", deps.frame, deps.registered, u32(deps.entries.size()), deps.called,
            deps.missing, deps.picks, depUs(deps.total), depUs(deps.pickTime), depUs(deps.probe), depUs(deps.prepass));
        u64 overhead = 0;
        for (int i = 2; i >= 0; --i)
        {
            const auto& s = deps.stage[i];
            Msg("* [oh_dep_stage] frame=%u stage=%d same=%u invalid=%u enemy=%u item=%u plan=%u aim=%u cache=%u "
                "matched=%u strict=%u same_us=%.3f matched_us=%.3f strict_us=%.3f capture_us=%.3f window_us=%.3f",
                deps.frame, i, s.same, s.changed[0], s.changed[1], s.changed[2], s.changed[3], s.changed[4], s.changed[5],
                s.matched, s.strict, depUs(s.sameTime), depUs(s.matchedTime), depUs(s.strictTime), depUs(s.capture),
                depUs(deps.ready - s.end - overhead));
            overhead += s.capture;
        }
    }
#if defined(XR_ARCHITECTURE_X64)
    if (shadowDep.batch)
    {
        auto& s = shadowDep;
        s.batch->stop.store(true, std::memory_order_relaxed);
        if (deps.phases == 4 && deps.called)
            Msg("* [oh_dep_worker] frame=%u stage=%u jobs=%u requests=%u predicted=%u ready=%u equal=%u "
                "early=%u changed=%u snapshot_us=%.3f submit_us=%.3f query_us=%.3f equal_us=%.3f "
                "early_us=%.3f compare_us=%.3f", deps.frame, s.stage, u32(s.batch->jobs.size()), s.requests,
                s.predicted, s.onTime, s.equal, s.early, s.changed, depUs(s.capture), depUs(s.submit),
                depUs(s.query), depUs(s.saved), depUs(s.before), depUs(s.compare));
        shadowDep = {};
    }
#endif
    for (const auto& e : deps.entries)
        depIndex[e.id] = 0;
    deps.entries.clear();
    deps.frame = Device.dwFrame;
    deps.sampled = (Device.dwFrame & 7u) == 0;
    deps.registered = deps.called = deps.missing = deps.picks = deps.phases = 0;
    deps.total = deps.pickTime = deps.ready = deps.prepass = deps.probe = 0;
    for (auto& s : deps.stage)
        s = {};
}

void OhDepQueue(CAI_Stalker& npc, DepCache read)
{
    if (!deps.sampled || deps.phases)
        return;
    ++deps.registered;
    const u16 id = npc.ID();
    if (depIndex[id])
        return;
    deps.readCache = read;
    deps.entries.emplace_back();
    auto& e = deps.entries.back();
    e.id = id;
    e.owner = &npc;
    depIndex[id] = u32(deps.entries.size());
}

void OhDepDrop(CAI_Stalker& npc)
{
#if defined(XR_ARCHITECTURE_X64)
    if (RecentFire::enabled())
        RecentFire::get().drop(npc);
#endif
    if (deps.sampled && depIndex[npc.ID()])
    {
        auto& e = deps.entries[depIndex[npc.ID()] - 1];
        if (e.owner == &npc)
            e.owner = nullptr;
    }
}

void OhDepStage(u32 index)
{
#if defined(XR_ARCHITECTURE_X64)
    if (index == 0)
        UpdateNeighbours::end();
    if (index == 0 && RecentFire::enabled())
        RecentFire::get().launch();
    else if (index && fire_pipeline::enabled() && RecentFire::enabled())
        RecentFire::get().checkpoint(index);
#endif
    if (!deps.sampled || deps.phases != index || deps.frame != Device.dwFrame)
        return;
    ++deps.phases;
    const u64 now = xray::perf::Ticks();
    if (index == 3)
    {
        deps.ready = now;
        deps.prepass = now - deps.stage[2].end;
        return;
    }
    for (auto& e : deps.entries)
    {
        if (e.owner && Level().Objects.net_Find(e.id) == e.owner)
            deps.read(*e.owner, e.stage[index]);
    }
    auto& s = deps.stage[index];
    s.end = xray::perf::Ticks();
    s.capture = s.end - now;
#if defined(XR_ARCHITECTURE_X64)
    depLaunch(index);
#endif
}

bool OhDepBegin(CAI_Stalker& npc)
{
    if (!deps.sampled || deps.phases != 4 || depCall.owner || deps.frame != Device.dwFrame)
        return false;
    const u64 start = xray::perf::Ticks();
    ++deps.called;
    depCall = {};
    depCall.owner = &npc;
    const u32 idx = depIndex[npc.ID()];
    if (idx && deps.entries[idx-1].owner == &npc && !deps.entries[idx-1].visited)
    {
        auto& e = deps.entries[idx-1];
        depCall.entry = &e;
        e.visited = true;
        DepInputs live{};
        deps.read(npc, live);
        for (u32 i = 0; i < 3; ++i)
        {
            const u32 diff = depCall.diff[i] = e.stage[i].changes(live);
            for (u32 k = 0; k < 6; ++k)
                if (diff & (1u << k))
                    ++deps.stage[i].changed[k];
        }
    }
    else
        ++deps.missing;
    depCall.begin = xray::perf::Ticks();
    deps.probe += depCall.begin - start;
    return true;
}

void OhDepEnd()
{
    const u64 elapsed = xray::perf::Ticks() - depCall.begin - depCall.timing;
    deps.total += elapsed;
    if (depCall.entry)
        for (u32 i = 0; i < 3; ++i)
            if (!depCall.diff[i])
            {
                ++deps.stage[i].same;
                deps.stage[i].sameTime += elapsed;
            }
    depCall.owner = nullptr;
}

static void depPick(u64 start, const Fvector& position, const Fvector& direction, float distance, float cut)
{
    const u64 end = xray::perf::Ticks();
    const u64 elapsed = end - start;
    ++deps.picks;
    deps.pickTime += elapsed;
    const DepRay actual{position, direction, distance, cut};
    if (depCall.entry)
        for (u32 i = 0; i < 3; ++i)
        {
            const auto& d = depCall.entry->stage[i];
            if (d.valid && d.weapon && d.ray.same(actual))
            {
                auto& s = deps.stage[i];
                ++s.matched;
                s.matchedTime += elapsed;
                if (!depCall.diff[i])
                {
                    ++s.strict;
                    s.strictTime += elapsed;
                }
            }
        }
    depCall.timing += xray::perf::Ticks() - end;
}
#endif


#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
void CAI_Stalker::queue_weapon_ray_geometry()
{
    if (RecentFire::enabled())
    {
        // A hint only: unexpected cache misses still use the normal live path.
        const bool due = m_pick_frame_id != Device.dwFrame && (m_ff_cache_item == u16(-1) ||
            Device.dwTimeGlobal - m_pick_time >= u32(npc_ff_pick_cache_ms) ||
            m_ff_cache_reused >= u32(npc_ff_pick_cache_frames));
        RecentFire::get().remember(*this, due);
    }
    const bool geometry = WeaponRayGeometry::Enabled();
    const bool earlyCandidates = EarlyFireCandidates::Enabled();
    if (!geometry && !earlyCandidates)
        return;
    using Skip = EarlyFireCandidates::Skip;
    const auto reject = [this, earlyCandidates](Skip reason)
    {
        if (earlyCandidates)
            EarlyFireCandidates::Get().reject(ID(), reason);
    };
    if (!smart_cast<CWeapon*>(inventory().ActiveItem()))
        return reject(Skip::Weapon);
    if (!animation().script_animations().empty() || animation().global_selector())
        return reject(Skip::Animation);
    if (sniper_fire_mode())
        return reject(Skip::Sniper);
    const auto stance = movement().body_state();
    if (stance != eBodyStateCrouch && stance != eBodyStateStand)
        return reject(Skip::Movement);
    const bool eyeRay = (stance == eBodyStateCrouch || movement().movement_type() == eMovementTypeStand) &&
        !weapon_shot_effector().IsActive();
    if (!earlyCandidates && !eyeRay)
        return;

    // The weapon branch only reads aim state. Never speculate through the missile branch.
    // Keep skeleton prediction restricted to its original eye rays.
    Fvector position = eye_matrix.c;
    Fvector direction = eye_matrix.k;
    if (!eyeRay)
        CAI_Stalker::g_fireParams(nullptr, position, direction);
    if (!_valid(position) || !_valid(direction) || fis_zero(direction.square_magnitude()))
        return reject(Skip::InvalidAim);
    const float distance = start_pick_distance();
    if (geometry && eyeRay)
        WeaponRayGeometry::Get().queue(ID(), position, direction, distance);
    if (earlyCandidates)
        EarlyFireCandidates::Get().queue(ID(), position, direction, distance,
            fire_pick_cut(memory().enemy().selected(), position, direction));
}
#endif

float CAI_Stalker::pick_distance()
{
    if (!inventory().ActiveItem())
        return (start_pick_distance());

    update_can_kill_info();
    return (m_pick_distance);
}

void CAI_Stalker::update_can_kill_info()
{
    if (m_pick_frame_id == Device.dwFrame)
        return;

    // 22-game-thread.md, step 1: a firing stalker nobody sees keeps its last pick for a while (see
    // CAI_Stalker::can_kill_pick_lod_reuse); m_pick_time stays the time of the real pick
    if (can_kill_pick_lod_reuse())
    {
        m_pick_frame_id = Device.dwFrame;
        PERF_INC(npc_oh_pick_reused);
        return;
    }

    Fvector position, direction;
    VERIFY(inventory().ActiveItem());
    g_fireParams(0, position, direction);

    // 24-critical-path.md, G2a: the pick cache of any firing stalker (see above the fast pick and ff_pick_cache_reuse)
    if (ff_pick_cache_reuse(position, direction))
    {
        m_pick_frame_id = Device.dwFrame;
        ++m_ff_cache_reused;
        PERF_INC(npc_ff_cache_hit);
        return;
    }

    m_pick_frame_id = Device.dwFrame;
    m_pick_time = Device.dwTimeGlobal;
    PERF_INC(npc_oh_pick_full);
    m_can_kill_member = false;
    m_can_kill_enemy = false;
    m_pick_distance = 0.f;

    // 22-game-thread.md, step 1b: npc/ff/pick - the time of the cast picks
    PERF_SCOPE(npc_ff_pick);
#if XR_PERF_METRICS
    FirePickSampleScope profile;
#endif
    // 24-critical-path.md, M11: the same time by the caller that paid for the pick of this frame
    PERF_SCOPE_IF(xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler, npc_ff_pick_oh);
    PERF_SCOPE_IF(xray::perf::TlFfCaller() == xray::perf::ff_caller::Think, npc_ff_pick_think);
    PERF_SCOPE_IF(xray::perf::TlFfCaller() == xray::perf::ff_caller::None, npc_ff_pick_other);

    // The fast pick (see above): the same 5 rays, can_kill_entity walks them over the candidates gathered once
    const float distance = start_pick_distance();
    // G2b: the cut - the enemy distance + npc_ff_pick_cut_behind. Only while the line of fire goes at the enemy (its
    // bounding sphere within the gather cone): a stalker firing elsewhere (the last known position of an enemy that
    // has moved, suppressive fire) keeps the full range, or a friend along that line beyond the cut is not seen
    const CEntityAlive* enemy = memory().enemy().selected();
    const float cut = fire_pick_cut(enemy, position, direction);
#if XR_PERF_METRICS
    const u64 depStart = depCall.owner == this ? xray::perf::Ticks() : 0;
#endif
    stalker_ff_gather(this, position, direction, distance, cut);
    Fvector aim_dir = direction;
    aim_dir.normalize_safe();
    const Fvector& self_pos = Position();
    for (const stalker_ff_candidate& cand : stalker_ff.candidates)
    {
        CEntityAlive* entity_alive = smart_cast<CEntityAlive*>(cand.object);
        if (!entity_alive || !entity_alive->g_Alive())
            continue;
        if (is_relation_enemy(entity_alive) &&
            (entity_alive != Actor() || memory().enemy().selected() == entity_alive))
            continue;
        const Fvector& other_pos = entity_alive->Position();
        if (_abs(other_pos.y - self_pos.y) >= 1.8f)
            continue;
        Fvector delta;
        delta.sub(other_pos, self_pos);
        const float dist_sqr_2d = delta.x * delta.x + delta.z * delta.z;
        const float along = delta.dotproduct(aim_dir);
        if (dist_sqr_2d < _sqr(0.55f) || (dist_sqr_2d < _sqr(0.95f) && along > -0.25f))
        {
            m_can_kill_member = true;
            break;
        }
    }
    const bool blocked_at_muzzle = m_can_kill_member;
    if (!blocked_at_muzzle)
        can_kill_entity_from(position, direction, distance);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    fire_pipeline::apply.finish();
#endif
#if XR_PERF_METRICS
    if (depStart)
        depPick(depStart, position, direction, distance, cut);
#endif
    stalker_ff.candidates.clear();
    if (ohStats.batches == 256)
    {
        Msg("* [oh_batch] shadow=%d batches=256 remote=%u used=%u rejected=%u errors=%u wait_us=%.1f "
            "split=%d remote_rays=%u local_rays=%u published=%u contested=%u",
            int(stalker_ff.shadow), ohStats.remote, ohStats.used, ohStats.rejected, ohStats.errors, ohStats.waitUs,
            int(stalker_ff.batch.split), ohStats.remoteRays, ohStats.localRays, ohStats.published, ohStats.contested);
        ohStats = {};
    }

    // A close ally blocked the shot before the ray. Share the conservative
    // answer within this frame only, never cache it as a measured range.
    if (blocked_at_muzzle)
    {
        m_pick_time = 0;
        m_ff_cache_item = u16(-1);
        m_ff_cache_reused = 0;
        return;
    }

    // G2a: the aim this pick was cast for
    m_ff_cache_position = position;
    m_ff_cache_direction = direction;
    m_ff_cache_direction.normalize_safe();
    m_ff_cache_range = distance;
    m_ff_cache_enemy = enemy ? enemy->ID() : u16(-1);
    m_ff_cache_item = inventory().ActiveItem() ? inventory().ActiveItem()->object_id() : u16(-1);
    m_ff_cache_reused = 0;
}

// 24-critical-path.md, G2a: whether the last real pick still holds for this aim (the conditions are listed above the
// fast pick). Counts the reason of every refusal
bool CAI_Stalker::ff_pick_cache_reuse(const Fvector& position, const Fvector& direction)
{
    if (!IsGameTypeSingle())
        return false;
    if (!m_pick_frame_id || m_ff_cache_item == u16(-1))
    {
        PERF_INC(npc_ff_cache_miss_target);
        return false;
    }
    if (Device.dwTimeGlobal - m_pick_time >= u32(npc_ff_pick_cache_ms) ||
        m_ff_cache_reused >= u32(npc_ff_pick_cache_frames))
    {
        PERF_INC(npc_ff_cache_miss_age);
        return false;
    }

    const CEntityAlive* enemy = memory().enemy().selected();
    const u16 enemy_id = enemy ? enemy->ID() : u16(-1);
    const CInventoryItem* item = inventory().ActiveItem();
    if (enemy_id != m_ff_cache_enemy || !item || item->object_id() != m_ff_cache_item)
    {
        PERF_INC(npc_ff_cache_miss_target);
        return false;
    }
    if (enemy && Position().distance_to_sqr(enemy->Position()) < _sqr(10.f))
    {
        PERF_INC(npc_ff_cache_miss_target);
        return false;
    }

    const MonsterSpace::SBoneRotation& body_angles = movement().body_orientation();
    const MonsterSpace::SBoneRotation& head_angles = movement().head_orientation();
    if (angle_difference(body_angles.current.yaw, body_angles.target.yaw) > 0.02f ||
        angle_difference(head_angles.current.yaw, head_angles.target.yaw) > 0.02f)
    {
        PERF_INC(npc_ff_cache_miss_moved);
        return false;
    }

    // The actor's fight and the actor near the line of fire always get a real pick
    if (this == Level().CurrentEntity() || this == Level().CurrentViewEntity())
    {
        PERF_INC(npc_ff_cache_miss_actor);
        return false;
    }
    if (const CActor* actor = Actor())
    {
        if (enemy_id == actor->ID())
        {
            PERF_INC(npc_ff_cache_miss_actor);
            return false;
        }
        // The distance from the actor's body (its position + 0.9 m up) to the segment the pick was cast along
        Fvector body = actor->Position();
        body.y += .9f;
        Fvector to_body;
        to_body.sub(body, m_ff_cache_position);
        const float along = _max(0.f, _min(m_ff_cache_range, to_body.dotproduct(m_ff_cache_direction)));
        Fvector nearest;
        nearest.mad(m_ff_cache_position, m_ff_cache_direction, along);
        if (nearest.distance_to_sqr(body) < _sqr(float(npc_ff_pick_cache_actor_dist)))
        {
            PERF_INC(npc_ff_cache_miss_actor);
            return false;
        }
    }

    // The muzzle moved less than 0.5 m and the aim turned less than half the side ray angle: every ray of the new fan
    // stays within half a ray spacing of a ray of the old one (a turn of a full side angle would put the new outer ray
    // twice the side angle from the old centre, a sector the cached pick never tested)
    Fvector aim = direction;
    aim.normalize_safe();
    if (position.distance_to_sqr(m_ff_cache_position) > _sqr(.5f) ||
        aim.dotproduct(m_ff_cache_direction) < _cos(stalker_ff_side_angle * .5f))
    {
        PERF_INC(npc_ff_cache_miss_moved);
        return false;
    }
    return true;
}

bool CAI_Stalker::undetected_anomaly()
{
    return (
        inside_anomaly() || brain().CStalkerPlanner::m_storage.property(StalkerDecisionSpace::eWorldPropertyAnomaly));
}

bool CAI_Stalker::inside_anomaly()
{
    xr_vector<IGameObject*>::const_iterator I = feel_touch.begin();
    xr_vector<IGameObject*>::const_iterator E = feel_touch.end();
    for (; I != E; ++I)
    {
        CCustomZone* zone = smart_cast<CCustomZone*>(*I);
        if (zone && (zone->restrictor_type() != RestrictionSpace::eRestrictorTypeNone))
        {
            if (smart_cast<CRadioactiveZone*>(zone))
                continue;

            return (true);
        }
    }
    return (false);
}

bool CAI_Stalker::zoom_state() const
{
    if (!inventory().ActiveItem())
        return (false);

    if ((movement().movement_type() != eMovementTypeStand) && (movement().body_state() != eBodyStateCrouch) &&
        !movement().path_completed())
        return (false);

    switch (CObjectHandler::planner().current_action_state_id())
    {
    case ObjectHandlerSpace::eWorldOperatorAim1:
    case ObjectHandlerSpace::eWorldOperatorAim2:
    case ObjectHandlerSpace::eWorldOperatorAimingReady1:
    case ObjectHandlerSpace::eWorldOperatorAimingReady2:
    case ObjectHandlerSpace::eWorldOperatorQueueWait1:
    case ObjectHandlerSpace::eWorldOperatorQueueWait2:
    case ObjectHandlerSpace::eWorldOperatorFire1:
    // we need this 2 operators to prevent fov/range switching
    case ObjectHandlerSpace::eWorldOperatorReload1:
    case ObjectHandlerSpace::eWorldOperatorReload2:
    case ObjectHandlerSpace::eWorldOperatorForceReload1:
    case ObjectHandlerSpace::eWorldOperatorForceReload2: return (true);
    }

    return (false);
}

void CAI_Stalker::update_range_fov(float& new_range, float& new_fov, float start_range, float start_fov)
{
    float range = start_range, fov = start_fov;

    if (zoom_state())
        inventory().ActiveItem()->modify_holder_params(range, fov);

    VERIFY2(start_fov < 180.f, make_string("[%s] %f", cName().c_str(), start_fov));
    VERIFY2(fov < 180.f, make_string("fix addon multiplier for weapon or scope %s (fov=%f)",
                             inventory().ActiveItem()->object().cName().c_str(), fov));

    return (inherited::update_range_fov(new_range, new_fov, range, fov));
}

bool CAI_Stalker::fire_make_sense()
{
    // if we do not have an enemy
    const CEntityAlive* enemy = memory().enemy().selected();
    if (!enemy)
        return (false);

    if ((pick_distance() + PRECISE_DISTANCE) < Position().distance_to(enemy->Position()))
        return (false);

    if (_abs(Position().y - enemy->Position().y) > FLOOR_DISTANCE)
        return (false);

    if (pick_distance() < NEAR_DISTANCE)
        return (false);

    if (memory().visual().visible_right_now(enemy))
        return (true);

    u32 last_time_seen = memory().visual().visible_object_time_last_seen(enemy);
    if (last_time_seen == u32(-1))
        return (false);

    if (Device.dwTimeGlobal > last_time_seen + FIRE_MAKE_SENSE_INTERVAL)
        return (false);

    // if we do not have a weapon
    const CInventoryItem* const best_item = best_weapon(); // 45-engine-ai-audit.md, N12: one call
    if (!best_item)
        return (false);

    // if we do not have automatic weapon
    const int weapon_type = best_item->object().ef_weapon_type();
    switch (StalkerSpace::convert_weapon_type(weapon_type))
    {
    case WeaponTypes::SubmashineGun:
    case WeaponTypes::MashineGun:
        break;
    default:
        return (false);
    }

    return (true);
}

// shot effector stuff
void CAI_Stalker::on_weapon_shot_start(CWeapon* weapon)
{
    weapon_shot_effector().SetRndSeed(m_weapon_shot_random_seed);
    weapon_shot_effector().Shot(weapon);
}

void CAI_Stalker::on_weapon_shot_update() {}
void CAI_Stalker::on_weapon_shot_stop() {}
void CAI_Stalker::on_weapon_shot_remove(CWeapon* weapon) {}
void CAI_Stalker::on_weapon_hide(CWeapon* weapon) {}
void CAI_Stalker::notify_on_wounded_or_killed(IGameObject* object)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(object);
    if (!stalker)
        return;

    if (!stalker->g_Alive())
        return;

    stalker->on_enemy_wounded_or_killed(this);

    typedef CAgentCorpseManager::MEMBER_CORPSES MEMBER_CORPSES;

    const MEMBER_CORPSES& corpses = agent_manager().corpse().corpses();
    if (std::find(corpses.begin(), corpses.end(), this) != corpses.end())
        return;

    agent_manager().corpse().register_corpse(this);
}

void CAI_Stalker::notify_on_wounded_or_killed()
{
    ALife::_OBJECT_ID last_hit_object_id = memory().hit().last_hit_object_id();
    if (last_hit_object_id == ALife::_OBJECT_ID(-1))
        return;

    IGameObject* object = Level().Objects.net_Find(last_hit_object_id);
    if (!object)
        return;

    notify_on_wounded_or_killed(object);
}

void CAI_Stalker::wounded(bool value)
{
    if (m_wounded == value)
        return;

    if (!g_Alive())
        return;

    if (value)
    {
        notify_on_wounded_or_killed();
        movement().abort_smart_cover();
    }

    m_wounded = value;

    if (!m_wounded && g_Alive())
        character_physics_support()->RequestCreateCharacterSafe();

    if (!m_wounded)
        return;

    if (critically_wounded())
    {
        remove_critical_hit();
        critical_wounded_state_stop();
    }

    character_physics_support()->RequestDestroyCharacter();

    if (!agent_manager().member().registered_in_combat(this))
        return;

    agent_manager().member().unregister_in_combat(this);
}

bool CAI_Stalker::wounded(const CRestrictedObject* object) const
{
    if (!wounded())
        return (false);

    VERIFY(object);
    if (!object->accessible(Position()))
        return (false);

    if (!object->accessible(ai_location().level_vertex_id()))
        return (false);

    return (true);
}

bool CAI_Stalker::use_default_throw_force() { return (false); }
bool CAI_Stalker::use_throw_randomness() { return (false); }
float CAI_Stalker::missile_throw_force()
{
    update_throw_params();
    return (m_throw_velocity.magnitude());
}

void CAI_Stalker::compute_throw_miss(u32 const vertex_id)
{
    float const throw_miss_radius = ::Random.randF(2.f, 5.f);
    u32 const try_count = 6;

    CLevelGraph const& level_graph = ai().level_graph();
    for (u32 i = 0; i < try_count; ++i)
    {
        Fvector const direction = Fvector().random_dir();
        Fvector const check_position = Fvector().mad(m_throw_target_position, direction, throw_miss_radius);
        u32 const check_vertex_id =
            level_graph.check_position_in_direction(vertex_id, m_throw_target_position, check_position);
        if (!level_graph.valid_vertex_id(check_vertex_id))
            continue;

        m_throw_target_position = check_position;
        return;
    }
}

void CAI_Stalker::throw_target_impl(const Fvector& position, IGameObject* throw_ignore_object)
{
    float distance_to_sqr = position.distance_to_sqr(m_throw_target_position);
    m_throw_actual = m_throw_actual && (distance_to_sqr < _sqr(.1f));
    m_throw_target_position = position;
    m_throw_ignore_object = throw_ignore_object;
    m_throw_ignore_object_id = throw_ignore_object ? throw_ignore_object->ID() : u16(0);
}

void CAI_Stalker::throw_target(const Fvector& position, IGameObject* throw_ignore_object)
{
    throw_target_impl(position, throw_ignore_object);
}

void CAI_Stalker::throw_target(const Fvector& position, u32 const vertex_id, IGameObject* throw_ignore_object)
{
    throw_target_impl(position, throw_ignore_object);
    compute_throw_miss(vertex_id);
}

// delete this function!!!!
bool CAI_Stalker::throw_check_error(
    float low, float high, const Fvector& position, const Fvector& velocity, const Fvector& gravity)
{
    return true;
}

void CAI_Stalker::check_throw_trajectory(const float& throw_time)
{
    m_throw_enabled = false;

    xr_vector<trajectory_pick>* trajectory_picks = NULL;
    xr_vector<Fvector>* collide_tris = NULL;
#ifdef DEBUG
    trajectory_picks = &m_throw_picks;
    collide_tris = &m_throw_collide_tris;
#endif // #ifdef DEBUG

    Fvector box_size = {0.f, 0.f, 0.f};
    // Fvector box_size				=	{ 0.1f, 0.1f , 0.1f };

    if (!trajectory_intersects_geometry(throw_time, m_throw_position, m_throw_target_position, m_throw_velocity,
            m_throw_collide_position, this, m_throw_ignore_object, rq_storage, trajectory_picks, collide_tris,
            box_size, m_throw_ignore_object_id))
    {
        m_throw_collide_position = Fvector().set(flt_max, flt_max, flt_max);
        m_throw_enabled = true;
    }
}

void CAI_Stalker::update_throw_params()
{
    if (m_throw_actual)
    {
        if (m_computed_object_position.similar(Position()))
        {
            if (m_computed_object_direction.similar(Direction()))
            {
                VERIFY(_valid(m_throw_velocity));
                return;
            }
        }
    }

    m_throw_actual = true;
    m_computed_object_position = Position();
    m_computed_object_direction = Direction();

#if 0
	m_throw_position		= eye_matrix.c;
#else
    m_throw_position = Position();

    CMissile* pMissile = dynamic_cast<CMissile*>(inventory().ActiveItem());
    if (!pMissile)
        pMissile = dynamic_cast<CMissile*>(inventory().ItemFromSlot(GRENADE_SLOT));
    if (pMissile)
    {
        static const LPCSTR third_person_offset_id = "third_person_throw_point_offset";

        if (!pSettings->line_exist(pMissile->cNameSect(), third_person_offset_id))
        {
            m_throw_position.y += 2.f;

            if (pMissile)
            {
                Fvector offset;
                XFORM().transform_dir(offset, pMissile->throw_point_offset());
                m_throw_position.add(offset);
            }
        }
        else
            m_throw_position.add(pSettings->r_fvector3(pMissile->cNameSect(), third_person_offset_id));
    }
#endif

    static float const distances[] = {30.f, 40.f, 50.f, 60.f};
    VERIFY(g_SingleGameDifficulty < sizeof(distances) / sizeof(distances[0]));
    float const max_distance = distances[g_SingleGameDifficulty];

    // computing velocity with minimum magnitude
    m_throw_velocity.sub(m_throw_target_position, m_throw_position);

    if (m_throw_velocity.magnitude() > max_distance)
    {
        m_throw_enabled = false;

#ifdef DEBUG
        m_throw_picks.clear();
#endif // DEBUG
        return;
    }

    float time = ThrowMinVelTime(m_throw_velocity, physics_world()->Gravity());
    TransferenceToThrowVel(m_throw_velocity, time, physics_world()->Gravity());

    check_throw_trajectory(time);

    m_throw_velocity.mul(::Random.randF(.99f, 1.01f));
}

void CAI_Stalker::on_throw_completed()
{
    agent_manager().member().on_throw_completed();
    m_last_throw_time = Device.dwTimeGlobal;
}

bool CAI_Stalker::critically_wounded()
{
    if (critical_wound_type() == critical_wound_type_dummy)
        return (false);

    if (!brain().CStalkerPlanner::m_storage.property(StalkerDecisionSpace::eWorldPropertyCriticallyWounded))
    {
        critical_wounded_state_stop();
        return (false);
    }

    return (true);
}

bool CAI_Stalker::critical_wound_external_conditions_suitable()
{
    if (movement().body_state() != eBodyStateStand)
        return (false);

    if (animation().non_script_need_update())
        return (false);

    CWeapon* active_weapon = smart_cast<CWeapon*>(inventory().ActiveItem());
    if (!active_weapon)
        return (false);

    if (movement().in_smart_cover())
        return (false);

    switch (active_weapon->animation_slot())
    {
    case 1: // pistols
    case 2: // automatic weapon
    case 3: // rifles
        break;
    default: return (false);
    }

    if (!agent_manager().member().registered_in_combat(this))
        return (false);

    //	Msg								("%6d executing critical hit",Device.dwTimeGlobal);
    animation().global().make_inactual();
    return (true);
}

void CAI_Stalker::remove_critical_hit()
{
    brain().CStalkerPlanner::m_storage.set_property(StalkerDecisionSpace::eWorldPropertyCriticallyWounded, false);

    animation().global().remove_callback(CStalkerAnimationPair::CALLBACK_ID(this, &CAI_Stalker::remove_critical_hit));
}

void CAI_Stalker::critical_wounded_state_start()
{
    brain().CStalkerPlanner::m_storage.set_property(StalkerDecisionSpace::eWorldPropertyCriticallyWounded, true);

    animation().global().add_callback(CStalkerAnimationPair::CALLBACK_ID(this, &CAI_Stalker::remove_critical_hit));
}

bool CAI_Stalker::can_cry_enemy_is_wounded() const
{
    if (!brain().initialized())
        return (false);

    if (brain().current_action_id() != StalkerDecisionSpace::eWorldOperatorCombatPlanner)
        return (false);

    if (!agent_manager().member().group_behaviour())
        return (false);

    typedef CActionPlannerActionScript<CAI_Stalker> planner_type;
    planner_type* planner = smart_cast<planner_type*>(&brain().current_action());
    if (!planner)
        return (false);

    if (!planner->initialized() || planner->solution().empty())
        return (false);

    switch (planner->current_action_id())
    {
    case StalkerDecisionSpace::eWorldOperatorGetReadyToKill:
    case StalkerDecisionSpace::eWorldOperatorGetReadyToDetour:
    case StalkerDecisionSpace::eWorldOperatorKillEnemy:
    case StalkerDecisionSpace::eWorldOperatorTakeCover:
    case StalkerDecisionSpace::eWorldOperatorLookOut:
    case StalkerDecisionSpace::eWorldOperatorHoldPosition:
    case StalkerDecisionSpace::eWorldOperatorDetourEnemy:
    case StalkerDecisionSpace::eWorldOperatorSearchEnemy:
    case StalkerDecisionSpace::eWorldOperatorKillEnemyIfNotVisible:
    case StalkerDecisionSpace::eWorldOperatorKillEnemyIfCriticallyWounded:
    case StalkerDecisionSpace::eWorldOperatorThrowGrenade:
    case StalkerDecisionSpace::eWorldOperatorGetDistance:
    case StalkerDecisionSpace::eWorldOperatorLowCover:
    case StalkerDecisionSpace::eWorldOperatorInSmartCover: return (true);
    case StalkerDecisionSpace::eWorldOperatorGetItemToKill:
    case StalkerDecisionSpace::eWorldOperatorRetreatFromEnemy:
    case StalkerDecisionSpace::eWorldOperatorPostCombatWait:
    case StalkerDecisionSpace::eWorldOperatorHideFromGrenade:
    case StalkerDecisionSpace::eWorldOperatorSuddenAttack:
    case StalkerDecisionSpace::eWorldOperatorKillEnemyIfPlayerOnThePath:
    case StalkerDecisionSpace::eWorldOperatorKillWoundedEnemy:
    case StalkerDecisionSpace::eWorldOperatorCriticallyWounded: return (false);
    default: NODEFAULT;
    }
#ifdef DEBUG
    return (false);
#endif // DEBUG
}

void CAI_Stalker::on_critical_wound_initiator(const CAI_Stalker* critically_wounded)
{
    if (!g_Alive())
        return;

    if (!can_cry_enemy_is_wounded())
        return;

    sound().play(eStalkerSoundEnemyCriticallyWounded);
}

void CAI_Stalker::on_enemy_wounded_or_killed(const CAI_Stalker* wounded_or_killed)
{
    if (!g_Alive())
        return;

    if (!can_cry_enemy_is_wounded())
        return;

    sound().play(eStalkerSoundEnemyKilledOrWounded);
}

bool CAI_Stalker::can_kill_member()
{
    if (!animation().script_animations().empty())
        return (false);

    update_can_kill_info();
    return (m_can_kill_member);
}

bool CAI_Stalker::can_kill_enemy()
{
    VERIFY(inventory().ActiveItem());
    update_can_kill_info();
    return (m_can_kill_enemy);
}

bool CAI_Stalker::too_far_to_kill_enemy(const Fvector& position)
{
#if 1
    return (false);
#else
    VERIFY(memory().enemy().selected());
    VERIFY(best_weapon());

    const float distance = position.distance_to(Position());
    const int weapon_type = best_weapon()->object().ef_weapon_type();
    switch (convert_weapon_type(weapon_type))
    {
    case WeaponTypes::Pistol:
        return (distance > 10.f);

    case WeaponTypes::Shotgun:
        return (distance > 5.f);

    case WeaponTypes::SniperRifle:
        return (distance > 70.f);

    default:
        return (distance > 5.f);
    }
#endif
}
