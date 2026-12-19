////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_stalker_fire.cpp
//	Created 	: 25.02.2003
//  Modified 	: 25.02.2003
//	Author		: Dmitriy Iassenev
//	Description : Fire and enemy parameters for monster "Stalker"
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "xrCore/Threading/TaskManager.hpp"
#include <chrono>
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
    base *= m_fRankDisperison;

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
        return;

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
                    float d_hit_power = (ap - BoneArmor) / ap;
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
    float power = param->m_holder->feel_vision_mtl_transp(result.O, result.element);
    param->m_power *= power;

    //	if (power >= .05f) {
    //		param->m_pick_distance			= result.range;
    //		return							(true);
    //	}

    if (!result.O)
    {
        if (param->m_power > param->m_power_threshold)
            return (true);

        param->m_pick_distance = result.range;
        return (false);
    }

    CEntityAlive* entity_alive = smart_cast<CEntityAlive*>(result.O);
    if (!entity_alive)
    {
        if (param->m_power > param->m_power_threshold)
            return (true);

        param->m_pick_distance = result.range;
        return (false);
    }

    if (param->m_holder->is_relation_enemy(entity_alive))
        param->m_can_kill_enemy = true;
    else
        param->m_can_kill_member = true;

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
int npc_ff_pick_cache_ms = 100; // ms: the oldest real pick the cache hands out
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
constexpr float stalker_ff_apex_back = 1.f;
constexpr float stalker_ff_far_margin = 1.f;
// A precise hit may lie a little outside the object's bounding sphere (a bone shape vs the spatial sphere): an object
// is tested this much before the ray enters its sphere, so its hits are still handed over in distance order
constexpr float stalker_ff_order_margin = .5f;

struct stalker_ff_candidate
{
    ICollisionForm* cform;
    Fsphere sphere; // the spatial sphere, the one q_ray tests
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
    ObjectHandlerRay rays[4];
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
    void compute(const xr_vector<stalker_ff_candidate>& candidates, unsigned fpControl)
    {
        ZoneScopedN("ObjectHandlerBatch/worker");
        executor = TaskManager::GetCurrentWorkerID();
        fpCompatible = (_mm_getcsr() & 0xffc0u) == fpControl;
        if (!fpCompatible)
            return;
        for (auto& ray : rays)
        {
            ray.range = limit;
            ray.skipped = 0;
            int count;
            float t[2];
            if (actor < candidates.size() && limit < distance &&
                candidates[actor].sphere.intersect(start, ray.direction, distance, count, t) == Fsphere::rpOriginOutside &&
                t[0] < distance && t[0] >= limit)
                ray.range = distance;

            gather(candidates, start, ray.direction, distance, ray.range, ray.entries, ray.skipped);
        }
    }
#endif
};

struct ObjectHandlerStats
{
    u32 batches{}, remote{}, used{}, rejected{}, errors{};
    double waitUs{};
};
thread_local ObjectHandlerStats ohStats;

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

// Gathers the candidates of one pick: the objects RayQuery would test (collidable game objects with an object
// collision form, the stalker itself left out) whose bounding sphere touches the cone around the aim direction.
// With the cut (G2b) the cone ends at the cut and the actor is added wherever it is (each ray tests its sphere)
void stalker_ff_gather(
    const CAI_Stalker* self, const Fvector& position, const Fvector& direction, float distance, float cut)
{
    stalker_ff_context& ctx = stalker_ff;
    ctx.candidates.clear();
    ctx.cut = cut;
    ctx.apply_cut = cut < distance;
    ctx.actor_index = u32(-1);
    PERF_INC(npc_ff_checks);
    PERF_SCOPE(npc_ff_gather); // 24-critical-path.md, M11: the spatial part of npc/ff/pick
#if XR_PERF_METRICS
    FirePickPhase profile(&FirePickStats::gather);
#endif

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
    const float far_distance = ctx.apply_cut ? ctx.cut : distance * _max(1.f, length);
    far_point.mad(apex, axis, stalker_ff_apex_back + far_distance + stalker_ff_far_margin);
    frustum._add(plane.build(far_point, axis));

    {
        // counted as spatial/q_frustum/ray: it stands for the q_ray of the rays
        SpatialCallerDefault spatial_caller(SpatialQueryCaller::ray);
        g_pGamePersistent->SpatialSpace.q_frustum(ctx.spatial, 0, STYPE_COLLIDEABLE, frustum);
    }

    IGameObject* actor = Actor();
    for (size_t i = 0; i < ctx.spatial.size(); ++i)
    {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
        // Keep the original spatial order. Only bring the next objects into cache.
        constexpr size_t lookahead = 12;
        if (i + lookahead < ctx.spatial.size())
            _mm_prefetch(reinterpret_cast<const char*>(ctx.spatial[i + lookahead]), _MM_HINT_T0);
#endif
        ISpatial* spatial = ctx.spatial[i];
        IGameObject* object = spatial->dcast_GameObject();
        if (!object || object == self)
            continue;
        ICollisionForm* cform = object->GetCForm();
        if (!cform || cform->Type() != cftObject)
            continue;
        if (object == actor)
            ctx.actor_index = u32(ctx.candidates.size());
        ctx.candidates.push_back({cform, spatial->GetSpatialData().sphere});
    }
    ctx.spatial.clear();

    // G2b: the actor behind the cut is still a candidate (the filter of the loop above)
    if (ctx.apply_cut && actor && ctx.actor_index == u32(-1))
    {
        ICollisionForm* cform = actor->GetCForm();
        if (cform && cform->Type() == cftObject && (actor->GetSpatialData().type & STYPE_COLLIDEABLE))
        {
            ctx.actor_index = u32(ctx.candidates.size());
            ctx.candidates.push_back({cform, actor->GetSpatialData().sphere});
        }
    }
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
    if (distance >= trace.blocker || trace.self.feel_vision_mtl_transp(nullptr, id) != 0.f)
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
    ::detail::stalker::fire::ray_query_param& params)
{
    stalker_ff_context& ctx = stalker_ff;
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
        // A negative threshold lets even zero power through, so there is no safe static cutoff.
        if (ray.flags != CDB::OPT_CULL || params.m_power_threshold < 0.f ||
            !stalker_ff_clipped_hits(*self, ray, range, static_hits))
        {
            const collide::ray_defs static_ray(ray.start, ray.dir, range, ray.flags, collide::rqtStatic);
            Level().ObjectSpace.RayQuery(static_hits, static_ray, nullptr, nullptr, nullptr, self);
        }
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
    for (;;)
    {
        const float t_static = static_next < static_count ? (*static_hits.r_get())[static_next].range : flt_max;
        const float t_pending = pending_next < ctx.pending.size() ? ctx.pending[pending_next].range : flt_max;
        const float t_hit = _min(t_static, t_pending);
        if (entry_next < entry_count && ctx.entries[entry_next].t <= t_hit)
        {
            // The walk got to this object: its precise test with the same ray, as RayQuery runs it
            ICollisionForm* cform = ctx.candidates[ctx.entries[entry_next].index].cform;
            // G2: precise tests of objects behind the cut (the enemy distance + npc_ff_pick_cut_behind) - the actor's
            // full-length rays
            PERF_ADD_IF(ctx.entries[entry_next].t + stalker_ff_order_margin >= ctx.cut, npc_ff_precise_behind, 1);
            ++entry_next;
            PERF_INC(npc_ff_precise_rays);
            {
#if XR_PERF_METRICS
                FirePickPhase profile(&FirePickStats::exact);
#endif
                Level().ObjectSpace.RayQuery(ctx.object_hits, cform, ray);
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
    const Fvector& position, const Fvector& direction, float distance, collide::rq_results& rq_storage)
{
    using namespace ::detail::stalker::fire;

    VERIFY(!fis_zero(direction.square_magnitude()));

    collide::ray_defs ray_defs(position, direction, distance, CDB::OPT_CULL, collide::rqtBoth);
    VERIFY(!fis_zero(ray_defs.dir.square_magnitude()));

    ray_query_param params(this, memory().visual().transparency_threshold(), distance);

    // 22-game-thread.md, step 1b: the fast pick, over the candidates update_can_kill_info gathered
    stalker_ff_ray(this, ray_defs, rq_storage, params);
    m_can_kill_enemy = m_can_kill_enemy || params.m_can_kill_enemy;
    m_can_kill_member = m_can_kill_member || params.m_can_kill_member;
    m_pick_distance = _max(m_pick_distance, params.m_pick_distance);
}

#ifdef XR_PERF_METRICS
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

void CAI_Stalker::can_kill_entity_from(const Fvector& position, Fvector direction, float distance)
{
    m_pick_distance = 0.f;
    rq_storage.r_clear();
    auto& ctx = stalker_ff;
    auto& batch = ctx.batch;
    Task* task = nullptr;
#if defined(XR_PERF_METRICS) && defined(XR_ARCHITECTURE_X64)
    static const bool shadow = strstr(Core.Params, "-oh_shadow") != nullptr;
    static const bool enabled = shadow || strstr(Core.Params, "-oh_batch") != nullptr;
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
        // The central ray only reads the candidate array, which stays alive until Wait.
        // Workers only access the sphere values.
        const unsigned fpControl = _mm_getcsr() & 0xffc0u;
        task = &TaskScheduler->AddTask([work = &batch, candidates = &ctx.candidates, fpControl]
        {
            work->compute(*candidates, fpControl);
        });
    }
#endif
    // Keep the central ray, exact dynamic queries and all weapon decisions on the original thread.
    can_kill_entity(position, direction, distance, rq_storage);
    if (task)
    {
        ZoneScopedN("ObjectHandlerBatch/wait");
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        TaskScheduler->Wait(*task);
        ohStats.waitUs += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        ++ohStats.batches;
        ohStats.remote += batch.executor != TaskManager::GetCurrentWorkerID();
        ohStats.rejected += !batch.fpCompatible;
    }
    if (m_can_kill_member && m_can_kill_enemy)
        return;

    const bool readyAfterWait = task && batch.fpCompatible;
    const Fvector* predicted = nullptr;
    bool compareAim = false;
#ifdef XR_PERF_METRICS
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
#ifdef XR_PERF_METRICS
            if (predicted && memcmp(&direction, &predicted[index], sizeof(Fvector)))
                ++seq.errors;
#endif
        }
    };

    side(0, yaw, pitch - safety_fire_angle);
    ctx.prepared = readyAfterWait ? &batch.rays[0] : nullptr;
    can_kill_entity(position, direction, distance, rq_storage);
    if (m_can_kill_member && m_can_kill_enemy)
        return;

    side(1, yaw, pitch + safety_fire_angle);
    ctx.prepared = readyAfterWait ? &batch.rays[1] : nullptr;
    can_kill_entity(position, direction, distance, rq_storage);
    if (m_can_kill_member)
        return;

    bool can_kill_enemy = m_can_kill_enemy;

    side(2, yaw - safety_fire_angle, pitch);
    ctx.prepared = readyAfterWait ? &batch.rays[2] : nullptr;
    can_kill_entity(position, direction, distance, rq_storage);
    m_can_kill_enemy = can_kill_enemy;
    if (m_can_kill_member)
        return;

    side(3, yaw + safety_fire_angle, pitch);
    ctx.prepared = readyAfterWait ? &batch.rays[3] : nullptr;
    can_kill_entity(position, direction, distance, rq_storage);
    m_can_kill_enemy = can_kill_enemy;
}

IC float CAI_Stalker::start_pick_distance() const
{
    float result = 50.f;
    if (!memory().enemy().selected())
        return (result);

    return (_max(result, memory().enemy().selected()->Position().distance_to(Position()) + 1.f));
}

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
    stalker_ff_gather(this, position, direction, distance, cut);
    can_kill_entity_from(position, direction, distance);
    stalker_ff.candidates.clear();
    if (ohStats.batches == 256)
    {
        Msg("* [oh_batch] shadow=%d batches=256 remote=%u used=%u rejected=%u errors=%u wait_us=%.1f",
            int(stalker_ff.shadow), ohStats.remote, ohStats.used, ohStats.rejected, ohStats.errors, ohStats.waitUs);
        ohStats = {};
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
        notify_on_wounded_or_killed();

    m_wounded = value;

    if (!m_wounded && g_Alive())
        character_physics_support()->RequestCreateCharacterSafe();

    if (!m_wounded)
        return;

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

    CMissile* const pMissile = dynamic_cast<CMissile*>(inventory().ActiveItem());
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
