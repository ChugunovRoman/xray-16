#include "StdAfx.h"
#include "control_run_attack.h"
#include "basemonster/base_monster.h"
#include "monster_velocity_space.h"
#include "control_animation_base.h"
#include "control_direction_base.h"
#include "control_movement_base.h"

void CControlRunAttack::load(LPCSTR section)
{
    if (!pSettings->line_exist(section, "Run_Attack_Dist") || !pSettings->line_exist(section, "Run_Attack_Delay"))
    {
        m_min_dist = 0.f;
        m_max_dist = 0.f;
        m_min_delay = 0;
        m_max_delay = 0;
        m_loaded = false;
        return;
    }

    read_distance(section, "Run_Attack_Dist", m_min_dist, m_max_dist);
    read_delay(section, "Run_Attack_Delay", m_min_delay, m_max_delay);
    m_loaded = true;
}

void CControlRunAttack::reinit()
{
    CControl_ComCustom<>::reinit();

    // CAI_Bloodsucker / CAI_Boar::Load add this ability after inherited::Load, i.e. after CBaseMonster::Load has
    // loaded the control manager (the same in OGSR and IX-Ray): load() was never called, the delays and distances
    // stayed uninitialized, and Random.randI(m_min_delay, m_max_delay) divided by zero when they were equal.
    // Load from the monster's own section here (reinit runs on every net_Spawn, before the ability can start).
    if (!m_loaded && m_object)
    {
        pcstr section = m_object->cNameSect().c_str();
        if (pSettings->line_exist(section, "Run_Attack_Dist") && pSettings->line_exist(section, "Run_Attack_Delay"))
            load(section);
    }

    m_time_next_attack = 0;
}

void CControlRunAttack::activate()
{
    m_man->capture_pure(this);
    m_man->subscribe(this, ControlCom::eventAnimationEnd);
    m_man->subscribe(this, ControlCom::eventAnimationStart);

    m_man->path_stop(this);
    m_man->move_stop(this);

    //////////////////////////////////////////////////////////////////////////

    const CEntityAlive* enemy = m_object->EnemyMan.get_enemy();
    IKinematicsAnimated* skel = m_object->Visual() ? smart_cast<IKinematicsAnimated*>(m_object->Visual()) : nullptr;
    const MotionID motion = skel ? skel->ID_Cycle_Safe("stand_attack_run_0") : MotionID();
    if (!enemy || !motion.valid())
    {
        m_man->notify(ControlCom::eventRunAttackEnd, 0);
        return;
    }

    SControlDirectionData* ctrl_dir = (SControlDirectionData*)m_man->data(this, ControlCom::eControlDir);
    VERIFY(ctrl_dir);
    ctrl_dir->heading.target_speed = 3.f;
    ctrl_dir->heading.target_angle = m_man->direction().angle_to_target(enemy->Position());

    //////////////////////////////////////////////////////////////////////////

    SControlAnimationData* ctrl_anim = (SControlAnimationData*)m_man->data(this, ControlCom::eControlAnimation);
    VERIFY(ctrl_anim);

    ctrl_anim->global.set_motion(motion);
    ctrl_anim->global.actual = false;
}

void CControlRunAttack::on_release()
{
    m_man->unlock(this, ControlCom::eControlPath);
    m_man->release_pure(this);
    m_man->unsubscribe(this, ControlCom::eventAnimationEnd);
    m_man->unsubscribe(this, ControlCom::eventAnimationStart);
}

bool CControlRunAttack::check_start_conditions()
{
    if (!m_loaded)
        return false;
    if (is_active())
        return false;
    if (m_man->is_captured_pure())
        return false;

    const CEntityAlive* enemy = m_object->EnemyMan.get_enemy();
    if (!enemy)
        return false;
    // check if faced enemy
    if (!m_man->direction().is_face_target(enemy, PI_DIV_6))
        return false;

    float dist = enemy->Position().distance_to(m_object->Position());
    // check distance to enemy
    if ((dist > m_max_dist) || (dist < m_min_dist))
        return false;

    // check if run state, speed
    SVelocityParam& velocity_run = m_object->move().get_velocity(MonsterMovement::eVelocityParameterRunNormal);
    if (!fsimilar(m_man->movement().velocity_current(), velocity_run.velocity.linear, 2.f))
        return false;

    if (m_time_next_attack > time())
        return false;

    if (!m_object || !m_object->Visual())
        return false;
    IKinematicsAnimated* skel = smart_cast<IKinematicsAnimated*>(m_object->Visual());
    if (!skel || !skel->ID_Cycle_Safe("stand_attack_run_0").valid())
        return false;

    return true;
}

void CControlRunAttack::on_event(ControlCom::EEventType type, ControlCom::IEventData* dat)
{
    switch (type)
    {
    case ControlCom::eventAnimationEnd:
    {
        // randI(min, max) divides by (max - min): a fixed delay (min == max) or an unloaded control must not crash
        m_time_next_attack =
            time() + (m_max_delay > m_min_delay ? Random.randI(m_min_delay, m_max_delay) : m_min_delay);
        m_man->notify(ControlCom::eventRunAttackEnd, 0);
        break;
    }
    case ControlCom::eventAnimationStart: // handle blend params
    {
        // set animation speed
        [[maybe_unused]] const auto ctrl_data_anim = static_cast<SControlAnimationData*>(m_man->data(this, ControlCom::eControlAnimation));
        VERIFY(ctrl_data_anim);

        const auto blend = m_man->animation().current_blend();
        VERIFY(blend);
        if (!blend || !m_object->EnemyMan.get_enemy() || fis_zero(blend->speed))
        {
            m_man->notify(ControlCom::eventRunAttackEnd, 0);
            return;
        }

        // animation time
        float anim_time = blend->timeTotal / blend->speed;

        // run velocity
        u32 velocity_mask = MonsterMovement::eVelocityParameterRunNormal;
        SVelocityParam& velocity = m_object->move().get_velocity(velocity_mask);

        // distance
        float path_dist = anim_time * velocity.velocity.linear;

        Fvector dir;
        dir.sub(m_object->EnemyMan.get_enemy()->Position(), m_object->Position());
        dir.normalize_safe();

        Fvector target_position;
        target_position.mad(m_object->Position(), dir, path_dist);

        if (!m_man->build_path_line(
                this, target_position, u32(-1), velocity_mask | MonsterMovement::eVelocityParameterStand))
        {
            m_man->notify(ControlCom::eventRunAttackEnd, 0);
        }
        else
        {
            // enable path
            SControlPathBuilderData* ctrl_path = (SControlPathBuilderData*)m_man->data(this, ControlCom::eControlPath);
            VERIFY(ctrl_path);
            ctrl_path->enable = true;

            m_man->lock(this, ControlCom::eControlPath);

            SControlMovementData* ctrl_move = (SControlMovementData*)m_man->data(this, ControlCom::eControlMovement);
            VERIFY(ctrl_move);
            ctrl_move->velocity_target = velocity.velocity.linear;
            ctrl_move->acc = flt_max;
        }
        break;
    }
    }
}
