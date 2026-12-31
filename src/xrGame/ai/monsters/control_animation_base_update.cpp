#include "StdAfx.h"
#include "control_animation_base.h"
#include "MutantEvolution.h"
#include "ai/monsters/controller/controller.h"
#include "ai/monsters/chimera/chimera.h"
#include "control_direction_base.h"
#include "control_movement_base.h"
#include "basemonster/base_monster.h"
#include "CharacterPhysicsSupport.h"
#include "PHMovementControl.h"
#include "detail_path_manager.h"
#include "monster_velocity_space.h"
#include "ai/monsters/control_path_builder_base.h"
namespace mutant_evolution {
    bool rat_sprint_pose(const CCustomMonster& monster);
    bool rat_jump_pose(const CCustomMonster& monster);
}

// DEBUG purpose only
#if 0
constexpr pcstr dbg_anim_name_table[] = {"eAnimStandIdle", "eAnimStandTurnLeft", "eAnimStandTurnRight",

    "eAnimSitIdle", "eAnimLieIdle",

    "eAnimSitToSleep", "eAnimLieToSleep", "eAnimStandSitDown", "eAnimStandLieDown", "eAnimLieStandUp",
    "eAnimSitStandUp", "eAnimStandLieDownEat", "eAnimSitLieDown", "eAnimLieSitUp", "eAnimSleepStandUp",

    "eAnimWalkFwd", "eAnimWalkBkwd", "eAnimWalkTurnLeft", "eAnimWalkTurnRight",

    "eAnimRun", "eAnimRunTurnLeft", "eAnimRunTurnRight", "eAnimFastTurn",

    "eAnimAttack", "eAnimAttackFromBack", "eAnimAttackRun",

    "eAnimEat", "eAnimSleep", "eAnimDie",

    "eAnimDragCorpse", "eAnimCheckCorpse", "eAnimScared", "eAnimAttackJump",

    "eAnimLookAround",

    "eAnimJump", "eAnimSteal",

    "eAnimJumpStart", "eAnimJumpGlide", "eAnimJumpFinish",

    "eAnimJumpLeft", "eAnimJumpRight",

    "eAnimStandDamaged", "eAnimWalkDamaged", "eAnimRunDamaged",

    "eAnimSniff", "eAnimHowling", "eAnimThreaten",

    "eAnimMiscAction_00", "eAnimMiscAction_01",

    "eAnimUpperStandIdle", "eAnimUpperStandTurnLeft", "eAnimUpperStandTurnRight",

    "eAnimStandToUpperStand", "eAnimUppperStandToStand",

    "eAnimUpperWalkFwd", "eAnimUpperThreaten", "eAnimUpperAttack",

    "eAnimAttackPsi",

    "eAnimTeleRaise", "eAnimTeleFire", "eAnimGraviPrepare", "eAnimGraviFire",

    "eAnimCount", "eAnimUndefined"};
#endif

//////////////////////////////////////////////////////////////////////////
// m_tAction processing
//////////////////////////////////////////////////////////////////////////

void CControlAnimationBase::update_frame()
{
    update();

    // raise event on velocity bounce
    CheckVelocityBounce();
}

void CControlAnimationBase::update()
{
    if (m_state_attack)
    {
        if (!mutant_evolution::possessed(*m_object) ||
            (!smart_cast<CChimera*>(m_object) && !mutant_evolution::possessed_rat(*m_object)))
            return;
        // Possession can begin while the AI's old stand_idle_ attack is still latched.
        m_state_attack = false;
    }

    // Установка Yaw
    if (m_object->control().path_builder().is_moving_on_path() && m_object->path().enabled())
        m_object->dir().use_path_direction(((spec_params & ASP_MOVE_BKWD) == ASP_MOVE_BKWD));

    SelectAnimation();
    SelectVelocities();

    // применить
    if (prev_motion != cur_anim_info().get_motion())
    {
        prev_motion = cur_anim_info().get_motion();
        select_animation();
    }
}

void CControlAnimationBase::clear_override_animation()
{
    m_override_animation = eAnimUndefined;
    m_override_animation_index = (u32)-1;
}

void CControlAnimationBase::set_override_animation(EMotionAnim anim, u32 index)
{
    if (m_override_animation == anim)
        return;

    if (anim != eAnimUndefined)
    {
        VERIFY2(m_override_animation == eAnimUndefined, "animation already overriden, call clear_override_animation");
    }

    m_override_animation = anim;
    m_override_animation_index = index;
}

void CControlAnimationBase::set_override_animation(pcstr name)
{
    for (u32 anim_type = 0; anim_type < m_anim_storage.size(); ++anim_type)
    {
        SAnimItem const* const anim_item = m_anim_storage[anim_type];

        if (!anim_item)
            continue;

        pcstr anim_name = anim_item->target_name.c_str();
        if (strstr(name, anim_name ? anim_name : "") == name)
        {
            pcstr const anim_index_string = name + anim_item->target_name.size();

            u32 anim_index = 0;
            sscanf(anim_index_string, "%d", &anim_index);
            set_override_animation((EMotionAnim)anim_type, anim_index);

            return;
        }
    }

    NODEFAULT;
}

//////////////////////////////////////////////////////////////////////////
// SelectAnimation
// In:	path, target_yaw, m_tAction
// Out:	установить анимацию в cur_anim_info().motion
void CControlAnimationBase::SelectAnimation()
{
    const bool possessed = mutant_evolution::possessed(*m_object);
    if (possessed)
        if (auto* chimera = smart_cast<CChimera*>(m_object))
        {
            // Resolve player actions before the generic attack latch can select an idle clip.
            const auto motion = chimera->player_animation(m_tAction);
            SetCurAnim(m_override_animation != eAnimUndefined ? m_override_animation : motion);
            return;
        }
    // Lain: added
    if (m_override_animation != eAnimUndefined)
    {
        SetCurAnim(m_override_animation);
        return;
    }

    EAction action = m_tAction;
    if (possessed && mutant_evolution::possessed_rat(*m_object))
    {
        if (mutant_evolution::rat_jump_pose(*m_object) && m_anim_storage[eAnimJumpGlide])
        {
            SetCurAnim(eAnimJumpGlide);
            return;
        }
        if (action == ACT_RUN)
        {
            const auto gait=mutant_evolution::rat_sprint_pose(*m_object)?eAnimMiscAction_00:eAnimMiscAction_01;
            if (m_anim_storage[gait])
            {
                SetCurAnim(gait);
                return;
            }
        }
    }
    if (possessed && action == ACT_RUN && smart_cast<CController*>(m_object))
    {
        SetCurAnim(eAnimMiscAction_00);
        return;
    }

    if (m_object->control().path_builder().is_moving_on_path() && m_object->path().enabled())
    {
        action = GetActionFromPath();
    }

    cur_anim_info().set_motion(m_tMotions[action].anim);

    m_object->CheckSpecParams(spec_params);

    if (prev_motion != cur_anim_info().get_motion())
        if (CheckTransition(prev_motion, cur_anim_info().get_motion()))
            return;

    if (!possessed)
    {
        CheckReplacedAnim();
        SetTurnAnimation();
    }
}

#define MOVE_TURN_ANGLE deg(30)

void CControlAnimationBase::SetTurnAnimation()
{
    float yaw_current, yaw_target;
    m_man->direction().get_heading(yaw_current, yaw_target);
    float delta_yaw = angle_difference(yaw_target, yaw_current);

    bool turn_left = true;
    if (from_right(yaw_target, yaw_current))
        turn_left = false;

    EPState anim_state = GetState(cur_anim_info().get_motion());
    if (IsStandCurAnim() && (anim_state == PS_STAND) && (!fis_zero(delta_yaw)))
    {
        m_object->SetTurnAnimation(turn_left);
        return;
    }

    if (m_object->control().path_builder().is_moving_on_path() && m_object->path().enabled() &&
        (delta_yaw > MOVE_TURN_ANGLE))
    {
        m_object->SetTurnAnimation(turn_left);
        return;
    }
}

//////////////////////////////////////////////////////////////////////////
// SelectVelocities
// In:	path, target_yaw, анимация
// Out:	установить linear и angular velocities,
//		по скорости движения выбрать финальную анимацию из Velocity_Chain
//		установить скорость анимации в соответствие с физ скоростью
void CControlAnimationBase::SelectVelocities()
{
    const auto motion = cur_anim_info().get_motion();
    if (motion == eAnimAttack && mutant_evolution::possessed_rat(*m_object))
    {
        cur_anim_info().speed._set_target(mutant_evolution::stat_value(7));
        set_animation_speed();
        return;
    }
    if (motion == eAnimWalkFwd || motion == eAnimRun ||
        ((motion == eAnimMiscAction_00 || motion == eAnimMiscAction_01) &&
            mutant_evolution::possessed_rat(*m_object)) ||
        (motion == eAnimMiscAction_00 && smart_cast<CController*>(m_object)))
    {
        const float speed = mutant_evolution::locomotion_speed(*m_object);
        if (speed >= 0.f)
        {
            // Player locomotion keeps its selected gait and only adjusts playback speed.
            const float gait_speed = std::max(.1f, _abs(m_anim_storage[motion]->velocity.velocity.linear));
            const float factor = std::clamp(speed / gait_speed, .08f, 2.f);
            cur_anim_info().speed._set_target(GetAnimSpeed(motion) * factor);
            set_animation_speed();
            return;
        }
    }

    // получить скорости движения по пути
    bool b_moving = m_object->control().path_builder().is_moving_on_path();
    SMotionVel path_vel;
    path_vel.set(0.f, 0.f);
    SMotionVel anim_vel;
    anim_vel.set(0.f, 0.f);

    if (b_moving)
    {
        u32 cur_point_velocity_index =
            m_object->movement().detail().path()[m_object->movement().detail().curr_travel_point_index()].velocity;

        u32 next_point_velocity_index = u32(-1);
        if (m_object->movement().detail().path().size() > m_object->movement().detail().curr_travel_point_index() + 1)
            next_point_velocity_index = m_object->movement()
                                            .detail()
                                            .path()[m_object->movement().detail().curr_travel_point_index() + 1]
                                            .velocity;

        // если сейчас стоит на месте и есть след точка (т.е. должен быть в движении),
        // то реализовать поворот на месте, а дальше форсировать скорость со следующей точки
        if ((cur_point_velocity_index == MonsterMovement::eVelocityParameterStand) &&
            (next_point_velocity_index != u32(-1)))
        {
            if (!m_object->control().direction().is_turning())
                cur_point_velocity_index = next_point_velocity_index;
        }

        const CDetailPathManager::STravelParams& current_velocity =
            m_object->movement().detail().velocity(cur_point_velocity_index);
        path_vel.set(_abs(current_velocity.linear_velocity), current_velocity.real_angular_velocity);
    }

    SAnimItem* item_it = m_anim_storage[cur_anim_info().get_motion()];
    VERIFY(item_it);

    // получить скорости движения по анимации
    anim_vel.set(item_it->velocity.velocity.linear, item_it->velocity.velocity.angular_real);
    // Boost only actual running gaits of the exact allied dogs affected
    // by the player howl; not walking, turning in place, jumps or bites.
    if (motion==eAnimRun || motion==eAnimRunDamaged || motion==eAnimRunTurnLeft || motion==eAnimRunTurnRight)
        anim_vel.linear*=mutant_evolution::dog_howl_factor(*m_object)*mutant_evolution::psy_dog_phantom_speed(*m_object);
    if (motion==eAnimWalkFwd || motion==eAnimWalkDamaged || motion==eAnimRun ||
        motion==eAnimRunDamaged || motion==eAnimRunTurnLeft || motion==eAnimRunTurnRight)
        anim_vel.linear*=mutant_evolution::predator_grip_factor(*m_object)*mutant_evolution::giant_stagger_factor(*m_object);

    //	// проверить на совпадение
    //	R_ASSERT(fsimilar(path_vel.linear,	anim_vel.linear));
    //	R_ASSERT(fsimilar(path_vel.angular,	anim_vel.angular));

    // установка линейной скорости
    if (m_object->state_invisible)
    {
        // если невидимый, то установить скорость из пути
        m_object->move().set_velocity(_abs(path_vel.linear));
    }
    else
    {
        if (fis_zero(_abs(anim_vel.linear)))
            stop_now();
        else
        {
            // - проверить на возможность торможения
            if (!accel_check_braking(-2.f, _abs(anim_vel.linear)))
            {
                m_object->move().set_velocity(_abs(anim_vel.linear));
                // no braking mode
            }
            else
            {
                m_object->move().stop_accel();
                // braking mode
            }
        }
    }

    // финальная корректировка скорости анимации по физической скорости

    if (!m_object->state_invisible && !fis_zero(anim_vel.linear))
    {
        EMotionAnim new_anim;
        float a_speed;

        if (accel_chain_get(m_man->movement().real_velocity(), cur_anim_info().get_motion(), new_anim, a_speed))
        {
            cur_anim_info().set_motion(new_anim);

            if (a_speed < 0.5f)
                a_speed += 0.5f;

            cur_anim_info().speed._set_target(a_speed);
        }
        else
            cur_anim_info().speed._set_target(-1.f);
    }
    else
        cur_anim_info().speed._set_target(-1.f);

    // NPC: keep path target and acceleration; render intermediate gait.
    if (!m_object->state_invisible && !mutant_evolution::possessed(*m_object) &&
        m_anim_storage[eAnimMiscAction_01] && m_anim_storage[eAnimMiscAction_00] &&
        pSettings->line_exist(m_object->cNameSect(),"species") &&
        xr_strcmp(pSettings->r_string(m_object->cNameSect(),"species"),"rat")==0 &&
        (motion==eAnimRun || motion==eAnimWalkFwd))
    {
        const float real=_abs(m_man->movement().real_velocity());
        if(real>=1.15f && real<2.6f)
        {
            cur_anim_info().set_motion(eAnimMiscAction_01);
            cur_anim_info().speed._set_target(GetAnimSpeed(eAnimMiscAction_01)*std::clamp(real/1.45f,.5f,1.8f));
        }
        else if(real>=2.6f && motion==eAnimRun)
        {
            cur_anim_info().set_motion(eAnimMiscAction_00);
            cur_anim_info().speed._set_target(GetAnimSpeed(eAnimMiscAction_00)*std::clamp(real/5.f,.5f,1.4f));
        }
    }
    set_animation_speed();

    // установка угловой скорости
    if (m_object->state_invisible)
        m_object->dir().set_heading_speed(path_vel.angular);
    else
    {
        item_it = m_anim_storage[cur_anim_info().get_motion()];
        VERIFY(item_it);

        // Melee?
        if (m_tAction == ACT_ATTACK)
        {
            float vel = item_it->velocity.velocity.angular_real;
            m_object->dir().set_heading_speed(
                vel * m_object->m_melee_rotation_factor); // todo: make as an external factor
        }
        else
            m_object->dir().set_heading_speed(item_it->velocity.velocity.angular_real);
    }
}

#define VELOCITY_BOUNCE_THRESHOLD 1.5f

void CControlAnimationBase::CheckVelocityBounce()
{
    Fvector temp_vec;
    m_object->character_physics_support()->movement()->GetCharacterVelocity(temp_vec);
    float prev_speed = m_prev_character_velocity;
    float cur_speed = temp_vec.magnitude();

    // prepare
    if (fis_zero(prev_speed))
        prev_speed = 0.01f;
    if (fis_zero(cur_speed))
        cur_speed = 0.01f;

    float ratio = ((prev_speed > cur_speed) ? (prev_speed / cur_speed) : (cur_speed / prev_speed));

    if (ratio > VELOCITY_BOUNCE_THRESHOLD)
    {
        if (prev_speed > cur_speed)
            ratio = -ratio;

        // prepare event
        SEventVelocityBounce event(ratio);
        m_man->notify(ControlCom::eventVelocityBounce, &event);
    }
    m_prev_character_velocity = cur_speed;
}

void CControlAnimationBase::ScheduledInit()
{
    spec_params = 0;
    accel_deactivate();
}
