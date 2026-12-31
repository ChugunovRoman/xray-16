#include "StdAfx.h"
#include "tushkano.h"
#include "tushkano_state_manager.h"

#include "ai/monsters/control_animation_base.h"
#include "ai/monsters/control_direction_base.h"
#include "ai/monsters/control_movement_base.h"
#include "ai/monsters/control_path_builder_base.h"

#include "ai/monsters/states/monster_state_rest.h"
#include "ai/monsters/states/monster_state_eat.h"
#include "ai/monsters/states/monster_state_attack.h"
#include "ai/monsters/states/monster_state_panic.h"
#include "ai/monsters/states/monster_state_hear_danger_sound.h"
#include "ai/monsters/states/monster_state_hitted.h"
#include "ai/monsters/states/monster_state_controlled.h"
#include "ai/monsters/states/monster_state_help_sound.h"

#include "EntityCondition.h"
#include "xrPhysics/PhysicsShell.h"
#include "CharacterPhysicsSupport.h"
#include "PHMovementControl.h"

// Keep stock corpse reservations and pathing. Rat only: one 4s feed.
class CStateRatV14Eat final : public CStateMonsterEat<CTushkano>
{
    using inherited=CStateMonsterEat<CTushkano>;
public:
    explicit CStateRatV14Eat(CTushkano* obj):inherited(obj){}
    void execute() override
    {
        if(xr_strcmp(pSettings->r_string(object->cNameSect(),"species"),"rat")!=0)
        {inherited::execute();return;}
        check_force_state();
        if(current_substate==u32(-1))
            reselect_state();
        if(current_substate==u32(-1))return;
        if(current_substate!=eStateEat_Eat)
        {inherited::execute();return;}
        auto* child=get_state_current();
        auto* meal=const_cast<CEntityAlive*>(object->CorpseMan.get_corpse());
        bool valid=meal && meal==corpse && !meal->g_Alive() && meal->m_fFood>0.f;
        if(valid)
        {
            Fvector at=meal->Position();
            if(meal->m_pPhysicsShell && meal->m_pPhysicsShell->isActive())
                at=object->character_physics_support()->movement()->PHCaptureGetNearestElemPos(meal);
            valid=at.distance_to(object->Position())<=object->db().m_fDistToCorpse+.5f;
        }
        if(valid)
        {
            object->set_action(ACT_EAT);
            object->set_state_sound(MonsterSound::eMonsterSoundEat);
            if(Device.dwTimeGlobal-child->time_started()<4000u)return;
            const float slices=std::max(0.f,object->db().m_fEatFreq*4.f);
            const float weight=std::max(.001f,object->db().m_fEatSliceWeight);
            const float taken=std::min(meal->m_fFood,slices*weight);
            if(taken>0.f)
            {
                meal->m_fFood=std::max(0.f,meal->m_fFood-taken);
                object->ChangeSatiety(object->db().m_fEatSlice*(taken/weight));
            }
        }
        m_time_last_eat=Device.dwTimeGlobal;
        prev_substate=current_substate;
        child->finalize();
        current_substate=u32(-1);
        object->set_action(ACT_STAND_IDLE);
    }
};

CStateManagerTushkano::CStateManagerTushkano(CTushkano* obj) : inherited(obj)
{
    add_state(eStateRest, xr_new<CStateMonsterRest<CTushkano>>(obj));
    add_state(eStateAttack, xr_new<CStateMonsterAttack<CTushkano>>(obj));
    add_state(eStateEat, xr_new<CStateRatV14Eat>(obj));
    add_state(eStateHearDangerousSound, xr_new<CStateMonsterHearDangerousSound<CTushkano>>(obj));
    add_state(eStatePanic, xr_new<CStateMonsterPanic<CTushkano>>(obj));
    add_state(eStateHitted, xr_new<CStateMonsterHitted<CTushkano>>(obj));
    add_state(eStateControlled, xr_new<CStateMonsterControlled<CTushkano>>(obj));
    add_state(eStateHearHelpSound, xr_new<CStateMonsterHearHelpSound<CTushkano>>(obj));
}

CStateManagerTushkano::~CStateManagerTushkano() {}
void CStateManagerTushkano::execute()
{
    u32 state_id = u32(-1);

    if (!object->is_under_control())
    {
        const CEntityAlive* enemy = object->EnemyMan.get_enemy();
        //		const CEntityAlive* corpse	=
        object->CorpseMan.get_corpse();

        if (enemy)
        {
            switch (object->EnemyMan.get_danger_type())
            {
            case eStrong: state_id = eStatePanic; break;
            case eWeak: state_id = eStateAttack; break;
            }
        }
        else if (object->HitMemory.is_hit())
        {
            state_id = eStateHitted;
        }
        else if (check_state(eStateHearHelpSound))
        {
            state_id = eStateHearHelpSound;
        }
        else if (object->hear_interesting_sound || object->hear_dangerous_sound)
        {
            state_id = eStateHearDangerousSound;
        }
        else
        {
            if (can_eat())
                state_id = eStateEat;
            else
                state_id = eStateRest;
        }
    }
    else
        state_id = eStateControlled;

    // установить текущее состояние
    select_state(state_id);

    // выполнить текущее состояние
    get_state_current()->execute();

    prev_substate = current_substate;
}
