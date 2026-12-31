#include "StdAfx.h"
#include "ai/monsters/pseudodog/psy_dog.h"
#include "xrAICore/Navigation/level_graph.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "xrServerEntities/xrServer_Object_Base.h"
#include "xrServer.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "Level.h"
#include "MutantEvolution.h"
#include "ai/monsters/control_movement_base.h"
#include "ai/monsters/control_path_builder_base.h"
#include "ai/monsters/monster_velocity_space.h"
#include "restricted_object.h"
#include "Actor.h"
#include "ai/monsters/mutant_psi_effectors.h"
#include "ActorEffector.h"
#include "ai/monsters/pseudodog/psy_dog_aura.h"
#include "ai/monsters/pseudodog/psy_dog_state_manager.h"
#include "alife_object_registry.h"
#include "xrServerEntities/xrServer_Objects_ALife_Monsters.h"
#include "xrNetServer/NET_Messages.h"

CPsyDog::CPsyDog()
{
    m_aura = xr_new<CPsyDogAura>(this);
    m_max_phantoms_count = 0;
    m_phantoms_die_time = NULL;
}
CPsyDog::~CPsyDog()
{
    xr_delete(m_aura);
    xr_free(m_phantoms_die_time);
}

void CPsyDog::Load(LPCSTR section)
{
    inherited::Load(section);

    m_aura->load(pSettings->r_string(section, "aura_effector"));

    // min and max
    m_min_phantoms_count = pSettings->read_if_exists<u8>(section, "Min_Phantoms_Count", 1);
    pSettings->read_if_exists(m_max_phantoms_count, section, "Phantoms_Count", "Max_Phantoms_Count", true);

    xr_free(m_phantoms_die_time);
    m_phantoms_die_time = xr_alloc<TTime>(m_max_phantoms_count);

    for (int i = 0; i < m_max_phantoms_count; ++i)
        m_phantoms_die_time[i] = s_phantom_immediate_respawn_flag;

    pSettings->read_if_exists(m_time_phantom_respawn, section, "Time_Phantom_Respawn", "Time_Phantom_Appear", true);
}

bool CPsyDog::net_Spawn(CSE_Abstract* dc)
{
    if (!inherited::net_Spawn(dc))
        return FALSE;

    return TRUE;
}
void CPsyDog::reinit()
{
    inherited::reinit();
    m_aura->reinit();
}
void CPsyDog::reload(LPCSTR section) { inherited::reload(section); }
//////////////////////////////////////////////////////////////////////////
// Register/Unregister
//////////////////////////////////////////////////////////////////////////

void CPsyDog::register_phantom(CPsyDogPhantom* phantom) { m_storage.push_back(phantom); }

void CPsyDog::unregister_phantom(CPsyDogPhantom* phantom)
{
    const auto it = std::find(m_storage.begin(), m_storage.end(), phantom);
    VERIFY(it != m_storage.end());
    if (it == m_storage.end())
        return;

    const auto idx = std::distance(m_storage.begin(), it);
    m_storage.erase(it);
    if (idx < m_max_phantoms_count)
        m_phantoms_die_time[idx] = time();
}

//////////////////////////////////////////////////////////////////////////
// Spawn phantom
//////////////////////////////////////////////////////////////////////////

bool CPsyDog::spawn_phantom()
{
    u32 node;
    const bool player = mutant_evolution::possessed(*this);
    if (!control().path_builder().get_node_in_radius(ai_location().level_vertex_id(),
            player ? 1.5f : 4.f, player ? 4.f : 8.f, player ? 24 : 5, node))
        return false;

    // set id to created server object
    //Alundaio:
    pcstr phantomSection = READ_IF_EXISTS(pSettings, r_string, this->get_section(), "phantom_section", "psy_dog_phantom");
    CSE_Abstract* phantom = Level().spawn_item(phantomSection, ai().level_graph().vertex_position(node), node, 0xffff, true);
    //Alundaio: END
    CSE_ALifeMonsterBase* pSE_Monster = smart_cast<CSE_ALifeMonsterBase*>(phantom);
    if (!pSE_Monster)
    {
        F_entity_Destroy(phantom);
        return false;
    }

    pSE_Monster->m_spec_object_id = ID();

    // spawn here
    NET_Packet P;
    phantom->Spawn_Write(P, TRUE);
    Level().Send(P, net_flags(TRUE));
    F_entity_Destroy(phantom);

    return true;
}

void CPsyDog::SpawnPlayerPhantoms(const CEntityAlive* target)
{
    if(PlayerPhantomsActive()) return; // One pack, one cooldown, no parallel summoning.
    ClearPlayerPhantoms();
    Center(m_player_phantom_origin);
    if (target && target->g_Alive() && !target->getDestroy() && is_relation_enemy(target))
    {
        m_player_phantom_target = target->ID();
        m_player_phantom_target_name = target->cName();
    }
    m_player_phantom_until = Device.dwTimeGlobal + u32(mutant_evolution::psy_dog_pack_duration(*this));
    for (u8 i = 0; i < std::min<u8>(m_max_phantoms_count,u8(mutant_evolution::psy_dog_pack_count(*this))); ++i)
        spawn_phantom();
}

void CPsyDog::ClearPlayerPhantoms()
{
    m_player_phantom_target = u16(-1);
    m_player_phantom_target_name = nullptr;
    m_player_phantom_until = 0;
    delete_all_phantoms();
}

u32 CPsyDog::PlayerRemaining() const
{return PlayerPhantomsActive()?m_player_phantom_until-Device.dwTimeGlobal:0;}
bool CPsyDog::PlayerPhantomsActive() const
{
    return g_Alive() && m_player_phantom_until && s32(m_player_phantom_until - Device.dwTimeGlobal) > 0;
}

CEntityAlive* CPsyDog::PlayerPhantomTarget()
{
    if (!PlayerPhantomsActive())
        return nullptr;
    auto* target = smart_cast<CEntityAlive*>(Level().Objects.net_Find(m_player_phantom_target));
    if (target && !target->getDestroy() && target->g_Alive() && target->cName() == m_player_phantom_target_name && is_relation_enemy(target))
        return target;

    // A summon remains useful without a melee hit. Acquire a visible enemy when one approaches.
    xr_vector<IGameObject*> nearby;
    Fvector origin;
    origin=m_player_phantom_origin;
    const float radius=mutant_evolution::psy_dog_search_radius(*this);
    Level().ObjectSpace.GetNearest(nearby, origin, radius, this);
    float closest = radius;
    target = nullptr;
    for (auto* object : nearby)
    {
        auto* candidate = smart_cast<CEntityAlive*>(object);
        if (!candidate || candidate == Actor() || !candidate->g_Alive() || candidate->getDestroy() ||
            candidate->cNameSect() == "gw_evolution_rat_companion" || !is_relation_enemy(candidate))
            continue;
        if (const auto* phantom = smart_cast<CPsyDogPhantom*>(candidate); phantom && phantom->BelongsTo(*this))
            continue;
        Fvector center, direction;
        candidate->Center(center);
        direction.sub(center, origin);
        const float distance = direction.magnitude();
        if (distance <= EPS_L || distance >= closest)
            continue;
        direction.div(distance);
        collide::rq_result hit;
        if (Level().ObjectSpace.RayPick(origin, direction, distance, collide::rqtBoth, hit, this) &&
            hit.O != candidate)
            continue;
        closest = distance;
        target = candidate;
    }
    m_player_phantom_target = target ? target->ID() : u16(-1);
    m_player_phantom_target_name = target ? target->cName() : shared_str{};
    return target;
}

//////////////////////////////////////////////////////////////////////////
// Destroy all phantoms
//////////////////////////////////////////////////////////////////////////
void CPsyDog::delete_all_phantoms()
{
    for (xr_vector<CPsyDogPhantom*>::iterator it = m_storage.begin(); it != m_storage.end(); ++it)
        (*it)->destroy_from_parent();

    m_storage.clear();
}

void CPsyDog::Think()
{
    inherited::Think();
    if (!g_Alive())
        return;

    m_aura->update_schedule();

    // check spawn / destroy phantoms
    if (EnemyMan.get_enemy() && get_phantoms_count() < m_max_phantoms_count)
    {
        for (int i = 0; i < m_max_phantoms_count; ++i)
        {
            if (m_phantoms_die_time[i] != s_phantom_alive_flag &&
                time() > m_phantoms_die_time[i] + m_time_phantom_respawn)
            {
                if (spawn_phantom())
                    m_phantoms_die_time[i] = s_phantom_alive_flag;
            }
        }
    }
    else
    {
        if (!EnemyMan.get_enemy() && !m_storage.empty())
        {
            delete_all_phantoms();
        }
    }
}

void CPsyDog::net_Destroy()
{
    delete_all_phantoms();
    inherited::net_Destroy();
}

void CPsyDog::Die(IGameObject* who)
{
    inherited::Die(who);
    m_aura->on_death();
    delete_all_phantoms();
}

IStateManagerBase* CPsyDog::create_state_manager() { return xr_new<CStateManagerPsyDog>(this); }
u8 CPsyDog::get_phantoms_count() { return u8(m_storage.size()); }
//////////////////////////////////////////////////////////////////////////
// Phantom Psy Dog
//////////////////////////////////////////////////////////////////////////
CPsyDogPhantom::CPsyDogPhantom() {}
CPsyDogPhantom::~CPsyDogPhantom() {}
bool CPsyDogPhantom::net_Spawn(CSE_Abstract* dc)
{
    if (!inherited::net_Spawn(dc))
        return FALSE;

    CSE_ALifeMonsterBase* se_monster = smart_cast<CSE_ALifeMonsterBase*>(dc);
    m_parent_id = se_monster->m_spec_object_id;
    m_parent = 0;
    VERIFY(m_parent_id != 0xffff);

    if(!try_to_register_to_parent())
        return FALSE;

    setVisible(FALSE);
    setEnabled(FALSE);

    // load effector
    // Load psi postprocess --------------------------------------------------------

    load_effector(cNameSect().c_str(), "appear_effector", m_appear_effector);

    // --------------------------------------------------------------------------------
    m_particles_appear = pSettings->r_string(cNameSect(), "particles_appear");
    m_particles_disappear = pSettings->r_string(cNameSect(), "particles_disappear");

    m_time_spawned = time();

    return (TRUE);
}

const u32 pmt_time_wait_parent = 10000;

void CPsyDogPhantom::Think()
{
    if (is_wait_to_destroy_object())
        return;
    if (m_parent && mutant_evolution::possessed(*m_parent))
    {
        if (!m_parent->PlayerPhantomsActive())
        {
            destroy_me();
            return;
        }
        if (m_state == eWaitToAppear)
        {
            m_state = eAttack;
            setVisible(TRUE);
            setEnabled(TRUE);
            CParticlesPlayer::StartParticles(m_particles_appear, Fvector().set(0.f, .1f, 0.f), ID());
        }
        auto* target = m_parent->PlayerPhantomTarget();
        if (!target)
        {
            // Keep an untargeted summon visible for its full lifetime.
            path().disable_path();
            set_action(ACT_STAND_IDLE);
            return;
        }
        if (EnemyMan.get_enemy() != target)
            EnemyMan.force_enemy(target);
        path().enable_path();
        inherited::Think();
        return;
    }
    inherited::Think();

    if(!try_to_register_to_parent())
        return;

    if (m_parent && m_parent->Position().distance_to(Position()) > 30)
    {
        destroy_me();
        return;
    }

    // still have no parent ?
    if (!m_parent)
    {
        // if there is no parent long period of time - destroy me
        if (m_time_spawned + pmt_time_wait_parent > time())
            destroy_me();
        return;
    }

    if (m_state != eWaitToAppear)
        return;

    EnemyMan.transfer_enemy(m_parent);

    // SVelocityParam &velocity_run = move().get_velocity(MonsterMovement::eVelocityParameterRunNormal);
    // if (control().movement().real_velocity() < 2*velocity_run.velocity.linear/3) return;
    if (EnemyMan.get_enemy())
        if (!control().direction().is_face_target(EnemyMan.get_enemy(), PI_DIV_6))
            return;

    Fvector target;
    target.mad(Position(), Direction(), 10.f);

    // нода в прямой видимости?
    control().path_builder().restrictions().add_border(Position(), target);
    u32 node = ai().level_graph().check_position_in_direction(ai_location().level_vertex_id(), Position(), target);
    control().path_builder().restrictions().remove_border();
    // if (!ai().level_graph().valid_vertex_id(node) || !control().path_builder().accessible(node)) return;

    if (ai().level_graph().valid_vertex_id(node) && control().path_builder().accessible(node))
    {
        target.y += 1.f;
        com_man().jump(target);
    }

    m_state = eAttack;

    setVisible(TRUE);
    setEnabled(TRUE);

    CParticlesPlayer::StartParticles(m_particles_appear, Fvector().set(0.0f, 0.1f, 0.0f), ID());

    if (!Actor() || mutant_evolution::mutant_psi_view_immune() ||
        (EnemyMan.get_enemy() != Actor() && !mutant_evolution::human_host_psi_target(EnemyMan.get_enemy())))
        return;

    Actor()->Cameras().AddCamEffector(xr_new<CMonsterPsiCamEffector>(m_appear_effector.ce_time, m_appear_effector.ce_amplitude,
        m_appear_effector.ce_period_number, m_appear_effector.ce_power));
    Actor()->Cameras().AddPPEffector(xr_new<CMonsterPsiPPEffector>(
        m_appear_effector.ppi, m_appear_effector.time, m_appear_effector.time_attack, m_appear_effector.time_release));
}

// void CPsyDogPhantom::Hit(float P,Fvector &dir,IGameObject*who,s16 element,Fvector p_in_object_space,float impulse,
// ALife::EHitType hit_type)
void CPsyDogPhantom::Hit(SHit* pHDS)
{
    if (is_wait_to_destroy_object())
        return;
    if ((pHDS->who == EnemyMan.get_enemy()) && (pHDS->who != 0))
    {
        if(auto* destroyer=smart_cast<const CEntityAlive*>(pHDS->who))
            mutant_evolution::psy_dog_phantom_destroyed(*this,*destroyer);
        destroy_me();
    }
}

void CPsyDogPhantom::net_Destroy()
{
    Fvector center;
    Center(center);
    PlayParticles(m_particles_disappear, center, Fvector().set(0.f, 1.f, 0.f));

    if (m_parent && !is_wait_to_destroy_object())
    {
        m_parent->unregister_phantom(this);
        m_parent = 0;
        m_parent_id = 0xffff;
    }

    inherited::net_Destroy();
}

void CPsyDogPhantom::Die(IGameObject* who)
{
    inherited::Die(who);
    destroy_me();
}

bool CPsyDogPhantom::try_to_register_to_parent()
{
    // parent not ready yet
    if (m_parent)
        return false;

    IGameObject* obj = Level().Objects.net_Find(m_parent_id);
    if (obj)
    {
        CPsyDog* dog = smart_cast<CPsyDog*>(obj);

        if (!dog)
            return false;

        m_parent = dog;
        m_parent->register_phantom(this);

        movement().restrictions().add_restrictions(m_parent->movement().restrictions().out_restrictions(),
            m_parent->movement().restrictions().in_restrictions());

        m_state = eWaitToAppear;
    }

    return true;
}

void CPsyDogPhantom::destroy_me()
{
    VERIFY(!is_wait_to_destroy_object());

    if (m_parent)
    {
        m_parent->unregister_phantom(this);
        m_parent = 0;
        m_parent_id = 0xffff;
    }

    NET_Packet P;
    u_EventGen(P, GE_DESTROY, ID());
    u_EventSend(P);
}

void CPsyDogPhantom::destroy_from_parent()
{
    m_parent_id = 0xffff;

    NET_Packet P;
    u_EventGen(P, GE_DESTROY, ID());
    u_EventSend(P);
}
