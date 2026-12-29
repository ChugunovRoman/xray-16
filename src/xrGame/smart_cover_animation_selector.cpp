////////////////////////////////////////////////////////////////////////////
//	Module 		: smart_cover_animation_selector.cpp
//	Created 	: 07.09.2007
//	Author		: Alexander Dudin
//	Description : Animation selector for smart covers
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "smart_cover_animation_selector.h"
#include "ai/stalker/ai_stalker.h"
#include "smart_cover_animation_planner.h"
#include "smart_cover_planner_actions.h"
#include "script_game_object.h"
#include "Include/xrRender/KinematicsAnimated.h"
#include "stalker_animation_manager.h"
#include "smart_cover_planner_actions.h"
#include "stalker_movement_manager_smart_cover.h"
#include "Inventory.h"
#include "smart_cover.h"
#include "HudItem.h"
#include "Weapon.h"
#include "animation_movement_controller.h"

float g_smart_cover_animation_speed_factor = 1.f;

namespace
{
constexpr float kSmartCoverMarkLookahead = 0.1f;
constexpr float kSmartCoverMicroGapBridge = 0.15f;
constexpr u32 kSmartCoverPendingShotGraceMs = 250;

bool is_in_smart_cover_fire_window(const motion_marks& fire_marks, float prev_time, float curr_time)
{
    if (fire_marks.is_empty())
        return false;

    // Unshifted prev_time ensures lookahead warms up mark entry without shifting mark end early.
    if (fire_marks.is_mark_between(prev_time, curr_time + kSmartCoverMarkLookahead))
        return true;

    // Bridge micro-pulse gaps (< 0.15s, e.g. 50-72ms gaps in corner & combat_front OMF shoot_1 clips)
    // into one continuous firing window while preserving wider deliberate multi-burst pauses.
    const float next_dt = fire_marks.time_to_next_mark(curr_time);
    if (next_dt < kSmartCoverMicroGapBridge)
    {
        float gap_floor = curr_time + next_dt - kSmartCoverMicroGapBridge;
        clamp(gap_floor, 0.f, curr_time);
        if (fire_marks.is_mark_between(gap_floor, curr_time))
            return true;
    }

    return false;
}
} // namespace

namespace smart_cover
{
animation_selector::animation_selector(CAI_Stalker* object)
    : m_object(object)
{
    m_planner = xr_new<animation_planner>(object, "animation planner");
}

animation_selector::~animation_selector() { xr_delete(m_planner); }
void animation_selector::initialize()
{
    m_planner->initialize();

    // we need this, since we could change bone callbacks
    // which needs animation blends
    // but blends are not accessible since
    // we didn't called animation().update()
    // which is called on UpdateCL
    // and in case of RayQuery
    // our bone callback could be called
    // but UpdateCL is not called yet
    // and we will have
    // VERIFY	(*parameter->m_blend);
    m_callback_called = true;
    m_object->animation().update();

    m_first_time = true;
    reset_mark_tracking();
}

void animation_selector::finalize()
{
    reset_mark_tracking();
    if (!m_planner->initialized())
        return;

    m_planner->finalize();
}

void animation_selector::reset_mark_tracking()
{
    m_mark_active = false;
    m_mark_start_ammo = 0;
    m_mark_weapon_id = u16(-1);
    m_mark_start_time = 0;
}

action_base* animation_selector::current_operator() const
{
    return (&smart_cast<smart_cover::action_base&>(m_planner->current_action()));
}

// These clips start in one of two different local frames. Keep the firing frame through
// repeated shoot/look cycles even if the previous blend was stopped and lost its root motion.
static void anchor_tree_animation(CAI_Stalker& npc, const shared_str& animation)
{
    const auto& current = npc.movement().current_params();
    const auto* cover = current.cover();
    const auto* loophole = cover ? current.cover_loophole() : nullptr;
    if (!cover || !loophole)
        return;

    const auto& description = cover->get_description();
    if (!description)
        return;

    const pcstr profile = description->table_id().c_str();
    if (!profile)
        return;
    // Profile-local X/Z and yaw (degrees), measured at the end of the entry clip.
    Fvector offset;
    if (pSettings->line_exist(profile, "attack_offset"))
        offset = pSettings->r_fvector3(profile, "attack_offset");
    else if (xr_strcmp(profile, "gw_tactical_tree_left") == 0)
        offset.set(0.908f, 0.159f, -179.6f);
    else if (xr_strcmp(profile, "gw_tactical_tree_right") == 0)
        offset.set(-0.666f, 0.196f, 90.f);
    else
        return;

    Fmatrix anchor;
    anchor.rotation(cover->enter_direction(*loophole), Fvector().set(0.f, 1.f, 0.f));
    anchor.c = cover->fov_position(*loophole);
    const pcstr clip = animation.c_str();
    if (clip && strstr(clip, "_attack_") && !strstr(clip, "_attack_in_"))
    {
        // Last root key of loophole_4_attack_in_0 / loophole_5_attack_in_0.
        Fmatrix step;
        step.setHPB(deg2rad(offset.z), 0.f, 0.f);
        step.c.set(offset.x, 0.f, offset.y);
        anchor.mulB_43(step);
    }

    npc.animation().global().target_matrix(anchor);
    if (auto* controller = npc.animation_movement())
        controller->stop(); // NewBlend takes the new anchor instead of accumulating the prior clip's root.
}

MotionID animation_selector::select_animation(bool& animation_movement_controller)
{
    auto* skeleton = smart_cast<IKinematicsAnimated*>(m_object->Visual());
    if (!skeleton)
    {
        animation_movement_controller = false;
        return MotionID();
    }
    animation_movement_controller = true;

    if (m_callback_called)
    {
        if (m_planner->initialized())
        {
            current_operator()->on_animation_end();
            m_callback_called = false;

            m_previous_time = 0.f;
            reset_mark_tracking();
            if (!m_planner->initialized())
            {
                //				Msg				("%6d no planner update, planner is not initialized, exiting",
                // Device.dwTimeGlobal);
                return (m_object->animation().assign_global_animation(animation_movement_controller));
            }
        }

        //		Msg					("%6d updating planner", Device.dwTimeGlobal);
        m_planner->update();

        if (!m_planner->initialized())
        {
            //			Msg				("%6d planner is not initialized after update, exiting", Device.dwTimeGlobal);
            return (m_object->animation().assign_global_animation(animation_movement_controller));
        }

        current_operator()->on_no_mark();
        if (!current_operator()->is_animated_action())
            return (m_object->animation().assign_global_animation(animation_movement_controller));

        current_operator()->select_animation(m_animation);
        anchor_tree_animation(*m_object, m_animation);

        VERIFY(m_object->movement().current_params().cover());
        if (!m_object->movement().current_params().cover()->can_fire())
            return (skeleton->ID_Cycle(m_animation.c_str()));

#if 0 // ndef MASTER_GOLD
        if (!psAI_Flags.test((u32)aiUseSmartCoversAnimationSlot))
            return			(skeleton->ID_Cycle(m_animation.c_str()));

        VERIFY(m_object->inventory().ActiveItem());
        CHudItem* const		hud_item = smart_cast<CHudItem*>(m_object->inventory().ActiveItem());
        VERIFY(hud_item);

        string16			animation_slot_string;
        R_ASSERT(!_itoa_s(hud_item->animation_slot(), animation_slot_string, sizeof(animation_slot_string), 10));

        pstr				result;
        STRCONCAT(result, m_animation, "_slot_", animation_slot_string);

        MotionID			animation_id = skeleton->ID_Cycle_Safe(result);
        if (animation_id)
            return			(animation_id);

        STRCONCAT(result, m_animation, "_slot_2");
        animation_id = skeleton->ID_Cycle_Safe(result);
        VERIFY(animation_id);
        return				(animation_id);
#else // #ifndef MASTER_GOLD
        return (skeleton->ID_Cycle(m_animation.c_str()));
#endif // #ifndef MASTER_GOLD
    }

    VERIFY(m_animation._get());
    //	VERIFY				(m_first_time || m_object->animation().global().blend());
    MotionID result = skeleton->ID_Cycle(m_animation.c_str());
    if (m_first_time)
    {
        m_first_time = false;
        m_previous_time = 0.f;
        reset_mark_tracking();
        current_operator()->on_no_mark();
        return (result);
    }

    CBlend const* const blend = m_object->animation().global().blend();
    if (!blend)
    {
        m_previous_time = 0.f;
        reset_mark_tracking();
        current_operator()->on_no_mark();
        return (result);
    }

    VERIFY(blend->motionID == result);
    CMotionDef* motion_def = skeleton->LL_GetMotionDef(result);

    typedef xr_vector<motion_marks> Marks;
    Marks const& marks = motion_def->marks;
    if (marks.size() < 3 || marks[2].is_empty())
    {
        reset_mark_tracking();
        current_operator()->on_no_mark();
        return (result);
    }

    float time_current = _max(0.f, blend->timeCurrent);
    float previous_time = m_previous_time;
    m_previous_time = time_current;
    // Slipch told me, that timeCurrent can decrease (setup to 0.f) during animation playing
    // therefore we need here to clamp previous value
    clamp(previous_time, 0.f, time_current);
    // first 2 should be footsteps
    const bool in_fire_window = is_in_smart_cover_fire_window(marks[2], previous_time, time_current);
    auto const* cover = m_object->movement().current_params().cover();
    CWeapon const* active_weapon = smart_cast<CWeapon const*>(m_object->inventory().ActiveItem());
    // The animation can outlive a script's fire request. Do not start or extend
    // a shot after the selector has switched to lookout or idle.
    if (cover && cover->get_object().script_only())
    {
        const auto& goal = m_planner->target_state().conditions();
        if (goal.empty() || (goal.front().condition() != StalkerDecisionSpace::eWorldPropertyLoopholeFire &&
            goal.front().condition() != StalkerDecisionSpace::eWorldPropertyLoopholeFireNoLookout))
        {
            reset_mark_tracking();
            current_operator()->on_no_mark();
            return result;
        }
    }
    if (in_fire_window)
    {
        if (!m_mark_active && cover && cover->can_fire())
        {
            m_mark_active = true;
            m_mark_start_time = Device.dwTimeGlobal;
            m_mark_weapon_id = active_weapon ? active_weapon->ID() : u16(-1);
            m_mark_start_ammo = active_weapon ? active_weapon->GetAmmoElapsed() : 0;
        }
        //	Msg					( "%d on_mark", Device.dwTimeGlobal );
        current_operator()->on_mark();
        return (result);
    }

    // Prevent frame-order CMD_STOP cancellation before CWeaponMagazined::UpdateCL() has fired
    // at least 1 round (e.g. short single-pulse marks or frame spikes), while still allowing
    // reload, misfire, empty mag, friendly LOF, or clip-end/exit transitions to stop immediately.
    if (m_mark_active && !m_object->can_kill_member() && cover && cover->can_fire() && active_weapon &&
        active_weapon->ID() == m_mark_weapon_id && !active_weapon->IsMisfire() &&
        active_weapon->GetAmmoElapsed() > 0 && active_weapon->GetAmmoElapsed() >= m_mark_start_ammo &&
        (active_weapon->GetState() == CWeapon::eIdle || active_weapon->GetState() == CWeapon::eFire) &&
        (Device.dwTimeGlobal - m_mark_start_time) < kSmartCoverPendingShotGraceMs)
    {
        current_operator()->on_mark();
        return (result);
    }

    reset_mark_tracking();
    current_operator()->on_no_mark();
    return (result);
}

void animation_selector::on_animation_end()
{
    VERIFY(!m_callback_called);
    m_callback_called = true;
}

void animation_selector::modify_animation(CBlend* blend)
{
    auto* skeleton = smart_cast<IKinematicsAnimated*>(m_object->Visual());
    if (!blend || !skeleton)
        return;

    CMotionDef* motion_def = skeleton->LL_GetMotionDef(blend->motionID);
    VERIFY(motion_def);
    blend->speed = motion_def->Speed() * g_smart_cover_animation_speed_factor;
}

void animation_selector::save(NET_Packet& packet) { m_planner->save(packet); }
void animation_selector::load(IReader& packet) { m_planner->load(packet); }
void animation_selector::setup(CAI_Stalker* object, CPropertyStorage* storage) { m_planner->setup(object, storage); }
} // namespace smart_cover
