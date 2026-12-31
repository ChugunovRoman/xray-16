#include "StdAfx.h"
#include <tracy/Tracy.hpp>
#include "step_manager.h"
#include "entity_alive.h"
#include "CustomMonster.h"
#include "MutantEvolution.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include "Include/xrRender/Kinematics.h"
#include "Level.h"
#include "GamePersistent.h"
#include "material_manager.h"
#include "xrEngine/profiler.h"
#include "IKLimbsController.h"
#include "npc_cpp_profile.h"

#ifdef DEBUG
BOOL debug_step_info = FALSE;
BOOL debug_step_info_load = FALSE;
#endif

extern float psHUDStepSoundVolume;

CStepManager::CStepManager() {}
CStepManager::~CStepManager() {}
IFactoryObject* CStepManager::_construct()
{
    m_object = smart_cast<CEntityAlive*>(this);
    VERIFY(m_object);
    return (m_object);
}

void CStepManager::reload(LPCSTR section)
{
    // Motion ids and blends belong to one skeleton instance.
    m_steps_map.clear();
    m_previous_anim_phase = -1.f;
    if (xr_strcmp(section, "gigant_normal") == 0)
        m_step_sound.giant_step.create("material\\large\\large_step1", st_Effect, SOUND_TYPE_WORLD);
    m_step_info.disable = true;
    m_blend = nullptr;
    m_legs_count = pSettings->r_u8(section, "LegsCount");
    LPCSTR anim_section = pSettings->r_string(section, "step_params");

    if (!pSettings->section_exist(anim_section))
    {
#ifdef DEBUG
        Msg("! no step_params section for :%s section :s", m_object->cName().c_str(), section);
#endif
        return;
    }
    VERIFY((m_legs_count >= MIN_LEGS_COUNT) && (m_legs_count <= MAX_LEGS_COUNT));

    SStepParam param;
    param.step[0].time = 0.1f; // avoid warning

    LPCSTR anim_name, val;
    string16 cur_elem;

    IKinematicsAnimated* skeleton_animated = smart_cast<IKinematicsAnimated*>(m_object->Visual());

    VERIFY3(skeleton_animated, "object is not animated", m_object->cNameVisual().c_str());
#ifdef DEBUG
    if (debug_step_info_load)
        Msg("loading step_params for object :%s, visual: %s, section: %s, step_params section: %s  ",
            m_object->cName().c_str(), m_object->cNameVisual().c_str(), section, anim_section);
#endif

    for (u32 i = 0; pSettings->r_line(anim_section, i, &anim_name, &val); ++i)
    {
        _GetItem(val, 0, cur_elem);

        param.cycles = u8(atoi(cur_elem));
        R_ASSERT(param.cycles >= 1);

        for (u32 j = 0; j < m_legs_count; j++)
        {
            _GetItem(val, 1 + j * 2, cur_elem);
            param.step[j].time = float(atof(cur_elem));
            _GetItem(val, 1 + j * 2 + 1, cur_elem);
            param.step[j].power = float(atof(cur_elem));
            VERIFY(_valid(param.step[j].power));
        }

        MotionID motion_id = skeleton_animated->ID_Cycle_Safe(anim_name);
        if (!motion_id)
        {
#ifdef DEBUG

            IKinematicsAnimated* KA = smart_cast<IKinematicsAnimated*>(m_object->Visual());
            VERIFY(KA);

            Msg("! (CStepManager::reload) no anim :%s object:%s, visual: %s, step_params section: %s ", anim_name,
                m_object->cName().c_str(), m_object->cNameVisual().c_str(), anim_section);

#endif
            continue;
        }
#ifdef DEBUG
        if (debug_step_info_load)
        {
            IKinematicsAnimated* KA = smart_cast<IKinematicsAnimated*>(m_object->Visual());
            VERIFY(KA);
            std::pair<LPCSTR, LPCSTR> anim_name = KA->LL_MotionDefName_dbg(motion_id);
            Msg("step_params loaded for object :%s, visual: %s, motion: %s, anim set: %s  ", m_object->cName().c_str(),
                m_object->cNameVisual().c_str(), anim_name.first, anim_name.second);
        }
#endif
        m_steps_map.emplace(motion_id, param);
    }

#ifdef DEBUG
    if (m_steps_map.empty())
        Msg("! no steps info loaded for :%s, section :s, step_params section: %s ", m_object->cName().c_str(), section,
            anim_section);
#endif
    // reload foot bones
    for (u32 i = 0; i < MAX_LEGS_COUNT; i++)
        m_foot_bones[i] = BI_NONE;
    reload_foot_bones();

    m_time_anim_started = 0;
    m_blend = 0;
}

void CStepManager::on_animation_start(MotionID motion_id, CBlend* blend)
{
    m_blend = blend;
    m_previous_anim_phase = -1.f;
    if (!m_blend)
        return;

    if (m_object->character_ik_controller())
        m_object->character_ik_controller()->PlayLegs(blend);

    m_time_anim_started = Device.dwTimeGlobal;

    // искать текущую анимацию в STEPS_MAP
    STEPS_MAP_IT it = m_steps_map.find(motion_id);
    if (it == m_steps_map.end())
    {
#ifdef DEBUG
        if (debug_step_info)
        {
            IKinematicsAnimated* KA = smart_cast<IKinematicsAnimated*>(m_object->Visual());
            VERIFY(KA);
            std::pair<LPCSTR, LPCSTR> anim_name = KA->LL_MotionDefName_dbg(motion_id);
            Msg("! no step_params found for object :%s, visual: %s, motion: %s, anim set: %s  ",
                m_object->cName().c_str(), m_object->cNameVisual().c_str(), anim_name.first, anim_name.second);
        }
#endif
        m_step_info.disable = true;
        return;
    }

    m_step_info.disable = false;
    m_step_info.params = it->second;
    m_step_info.cur_cycle = 1; // all cycles are 1-based

    for (u32 i = 0; i < m_legs_count; i++)
    {
        m_step_info.activity[i].handled = false;
        m_step_info.activity[i].cycle = m_step_info.cur_cycle;
    }

    VERIFY(m_blend);
}

void CStepManager::update(bool b_hud_view)
{
    ZoneScopedN("CStepManager::update");
    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StepUpdate);
    START_PROFILE("Step Manager")

    if (m_step_info.disable)
        return;
    if (!m_blend)
        return;

    float dist_sqr = m_object->Position().distance_to_sqr(Device.vCameraPosition);
    bool b_play = dist_sqr < 400.0f; // 20m
    // 28-plan.md S5 fixes (-ucl_workers 1): the step effects are the owner's. The material pick under the foot is a
    // physics ray (ODE), the step sound and the collision particles go to the main-only sound and particle queues and
    // event_on_step() is the object's own event. A worker UpdateCL keeps only the bookkeeping (the leg timers, the
    // cycle, the handled marks) and hands the mask of the legs whose step came to the owner as one event: the owner
    // plays them in the drain at this object's position in the workload order (CStepManager::apply_worker_step), the
    // same place and order as the serial walk. With no scope (main, -ucl_workers 0) the loop below is the old one.
    const bool worker = ucl_worker_active();
    u32 worker_legs = 0;

    // получить параметры шага
    SStepParam& step = m_step_info.params;
    u32 cur_time = Device.dwTimeGlobal;
    // Controlled retimed gait: detect actual animation phase crossings,
    // instead of recomputing a past wall-clock cycle from today's blend speed.
    const auto* monster = smart_cast<CCustomMonster*>(m_object);
    const bool player_flesh = monster && monster->cNameSect() == "flesh_normal" &&
        mutant_evolution::possessed(*monster);
    const bool phase_steps = player_flesh || (monster && step.cycles == 1 &&
        (monster->cNameSect() == "burer_normal" || monster->cNameSect() == "gigant_normal") &&
        mutant_evolution::possessed(*monster));
    float phase = 0.f, previous_phase = 0.f;
    bool wrapped = false;
    bool phase_ready = false;
    if (phase_steps)
    {
        const float duration = std::max(.001f, m_blend->timeTotal - SAMPLE_SPF - EPS);
        phase = std::clamp(m_blend->timeCurrent / duration, 0.f, 1.f);
        previous_phase = m_previous_anim_phase;
        phase_ready = previous_phase >= 0.f && m_blend->speed > EPS_S;
        wrapped = phase_ready && !m_blend->stop_at_end && phase < previous_phase;
        m_previous_anim_phase = phase;
    }
    else
        m_previous_anim_phase = -1.f;

    // время одного цикла анимации
    float cycle_anim_time = phase_steps ? 0.f : get_blend_time() / step.cycles;

    // пройти по всем ногам и проверить время
    SGameMtlPair* mtl_pair = 0;
    bool material_picked = false;

    for (u32 i = 0; i < m_legs_count; i++)
    {
        // если событие уже обработано для этой ноги, то skip
        if (!phase_steps && m_step_info.activity[i].handled && (m_step_info.activity[i].cycle == m_step_info.cur_cycle))
            continue;

        // вычислить смещённое время шага в соответствии с параметрами анимации ходьбы
        u32 offset_time = m_time_anim_started +
            u32(1000 * (cycle_anim_time * (m_step_info.cur_cycle - 1) + cycle_anim_time * step.step[i].time));
        const float phase_mark = step.step[i].time;
        bool crossed = phase_ready && (wrapped ? (phase_mark > previous_phase || phase_mark <= phase) :
            (phase_mark > previous_phase && phase_mark <= phase));
        if (player_flesh && phase_ready)
        {
            // Flesh stock OMF motions contain 6-8 repeated gait cycles.
            // Test the actual unwrapped animation interval, not elapsed time
            // divided by today's speed. A delayed frame never replays old beats.
            const float previous_cycle = previous_phase * step.cycles;
            const float current_cycle = (phase + (wrapped ? 1.f : 0.f)) * step.cycles;
            const float next_mark = std::floor(previous_cycle - phase_mark) + 1.f + phase_mark;
            crossed = current_cycle > previous_cycle && next_mark <= current_cycle;
        }
        if (phase_steps ? crossed : offset_time <= cur_time)
        {
            if (worker)
            {
                // the owner plays the step effects (inside 20 m, as here); the leg is marked handled below
                if (b_play)
                    worker_legs |= 1u << i;
            }
            else
            {
                // Beyond 20 m (b_play false) the step plays neither its sound nor its particles, the only users of the
                // material pair; event_on_step (the earthquake of the pseudogiant) does not read it. The pick is a ray
                // under the foot (os_RayPick), skipped there
                if (b_play && !material_picked)
                {
                    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StepMaterialPick);
                    mtl_pair = m_object->material().get_current_pair();

                    material_picked = true;
                }

                if (b_play && !mtl_pair)
                    break;

                // Играть звук
                if (b_play && is_on_ground())
                {
                    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StepSound);
                    m_step_sound.play_next(mtl_pair, m_object, m_step_info.params.step[i].power, b_hud_view);
                }

                // Играть партиклы
                if (b_play && !mtl_pair->CollideParticles.empty())
                {
                    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StepParticles);
                    LPCSTR ps_name =
                        mtl_pair->CollideParticles[ucl_worker_random().randI(0, mtl_pair->CollideParticles.size())].c_str();

                    //отыграть партиклы столкновения материалов
                    CParticlesObject* ps = CParticlesObject::Create(ps_name, TRUE);

                    // вычислить позицию и направленность партикла
                    Fmatrix pos;

                    // установить направление
                    pos.k.set(Fvector().set(0.0f, 1.0f, 0.0f));
                    Fvector::generate_orthonormal_basis(pos.k, pos.j, pos.i);

                    // установить позицию
                    pos.c.set(get_foot_position(ELegType(i)));

                    ps->UpdateParent(pos, Fvector().set(0.f, 0.f, 0.f));
                    GamePersistent().ps_needtoplay.push_back(ps);
                }

                // Play Camera FXs
                {
                    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StepEvent);
                    event_on_step();
                }
            }

            // обновить поле handle
            m_step_info.activity[i].handled = true;
            m_step_info.activity[i].cycle = m_step_info.cur_cycle;
        }
    }

    if (worker && worker_legs)
        ucl_worker_event(ucl_event_step, float(worker_legs), b_hud_view ? 1.f : 0.f);

    // определить текущий цикл
    if (!phase_steps && m_step_info.cur_cycle < step.cycles)
        m_step_info.cur_cycle = 1 + u8(float(cur_time - m_time_anim_started) / (1000.f * cycle_anim_time));

    // если анимация циклическая...
    u32 time_anim_end = phase_steps ? cur_time : m_time_anim_started + u32(get_blend_time() * 1000); // время завершения работы анимации
    if (!phase_steps && !m_blend->stop_at_end && (time_anim_end < cur_time))
    {
        m_time_anim_started = time_anim_end;
        m_step_info.cur_cycle = 1;

        for (u32 i = 0; i < m_legs_count; i++)
        {
            m_step_info.activity[i].handled = false;
            m_step_info.activity[i].cycle = m_step_info.cur_cycle;
        }
    }
    STOP_PROFILE
}

void CStepManager::apply_worker_step(u32 legs_mask, bool b_hud_view)
{
    // 28-plan.md S5 fixes (-ucl_workers 1): the owner's half of ucl_event_step, in the drain at the object's position -
    // the effects the serial branch of update() does (the material pair under the foot via the physics ray, the step
    // sound, the collision particles, event_on_step()) for the legs whose step came in that frame. These are the same
    // conditions the worker saw (disable / blend / the 20 m rule of the camera), so an object that left the rule
    // between the phase and the drain plays nothing, as the serial path would not have
    if (!legs_mask || m_step_info.disable || !m_blend)
        return;
    if (!(m_object->Position().distance_to_sqr(Device.vCameraPosition) < 400.0f))
        return;
    SGameMtlPair* mtl_pair = m_object->material().get_current_pair();
    if (!mtl_pair)
    {
        // the serial branch breaks out of the leg loop on an empty pair, leaving the legs unhandled: they are tried
        // again next frame
        for (u32 i = 0; i < m_legs_count; i++)
        {
            if (legs_mask & (1u << i))
                m_step_info.activity[i].handled = false;
        }
        return;
    }
    SStepParam& step = m_step_info.params;
    for (u32 i = 0; i < m_legs_count; i++)
    {
        if (!(legs_mask & (1u << i)))
            continue;
        if (is_on_ground())
            m_step_sound.play_next(mtl_pair, m_object, step.step[i].power, b_hud_view);
        if (!mtl_pair->CollideParticles.empty())
        {
            LPCSTR ps_name = mtl_pair->CollideParticles[ucl_worker_random().randI(0, mtl_pair->CollideParticles.size())].c_str();
            CParticlesObject* ps = CParticlesObject::Create(ps_name, TRUE);
            Fmatrix pos;
            pos.k.set(Fvector().set(0.0f, 1.0f, 0.0f));
            Fvector::generate_orthonormal_basis(pos.k, pos.j, pos.i);
            pos.c.set(get_foot_position(ELegType(i)));
            ps->UpdateParent(pos, Fvector().set(0.f, 0.f, 0.f));
            GamePersistent().ps_needtoplay.push_back(ps);
        }
        event_on_step();
    }
}

//////////////////////////////////////////////////////////////////////////
// Function for foot processing
//////////////////////////////////////////////////////////////////////////
Fvector CStepManager::get_foot_position(ELegType leg_type)
{
    R_ASSERT2(m_foot_bones[leg_type] != BI_NONE, "foot bone had not been set");

    IKinematics* pK = smart_cast<IKinematics*>(m_object->Visual());
    const Fmatrix& bone_transform = pK->LL_GetBoneInstance(m_foot_bones[leg_type]).mTransform;

    Fmatrix global_transform;
    global_transform.mul_43(m_object->XFORM(), bone_transform);

    return global_transform.c;
}

void CStepManager::load_foot_bones(CInifile::Sect& data)
{
    for (auto I = data.Data.cbegin(); I != data.Data.cend(); ++I)
    {
        const CInifile::Item& item = *I;

        u16 index = smart_cast<IKinematics*>(m_object->Visual())->LL_BoneID(item.second.c_str());
        VERIFY3(index != BI_NONE, "foot bone not found", item.second.c_str());

        if (xr_strcmp(item.first.c_str(), "front_left") == 0)
            m_foot_bones[eFrontLeft] = index;
        else if (xr_strcmp(item.first.c_str(), "front_right") == 0)
            m_foot_bones[eFrontRight] = index;
        else if (xr_strcmp(item.first.c_str(), "back_right") == 0)
            m_foot_bones[eBackRight] = index;
        else if (xr_strcmp(item.first.c_str(), "back_left") == 0)
            m_foot_bones[eBackLeft] = index;
    }
}

void CStepManager::reload_foot_bones()
{
    CInifile* ini = smart_cast<IKinematics*>(m_object->Visual())->LL_UserData();
    if (ini && ini->section_exist("foot_bones"))
    {
        load_foot_bones(ini->r_section("foot_bones"));
    }
    else
    {
        if (!pSettings->line_exist(m_object->cNameSect().c_str(), "foot_bones"))
            R_ASSERT2(false, "section [foot_bones] not found in monster user_data");
        load_foot_bones(pSettings->r_section(pSettings->r_string(m_object->cNameSect().c_str(), "foot_bones")));
    }

    // проверка на соответсвие
    int count = 0;
    for (u32 i = 0; i < MAX_LEGS_COUNT; i++)
        if (m_foot_bones[i] != BI_NONE)
            count++;

    VERIFY(count == m_legs_count);
}

float CStepManager::get_blend_time() { return (m_blend->timeTotal / m_blend->speed); }
void CStepManager::material_sound::play_next(
    SGameMtlPair* mtl_pair, CEntityAlive* object, float volume, bool b_hud_mode)
{
    auto* monster = smart_cast<CCustomMonster*>(object);
    const bool player_giant = monster && monster->cNameSect() == "gigant_normal" &&
        mutant_evolution::possessed(*monster) && giant_step._handle();
    if (player_giant)
    {
        // Original large creature impact asset, not the generic material boot.
        Fvector pos = object->Position();
        pos.y += .25f;
        if (b_hud_mode) pos.set(0.f, 0.f, 0.f);
        float vol = (b_hud_mode ? volume * psHUDStepSoundVolume : volume);
        float freq = Random.randF(.76f, .90f);
        giant_step.play_no_feedback(object, b_hud_mode ? sm_2D : 0, 0, &pos, &vol, &freq);
        mutant_evolution::psy_dog_hear_step(*object, vol);
        return;
    }
    if (mtl_pair->StepSounds.empty())
        return;

    const bool player_flesh = monster && monster->cNameSect() == "flesh_normal" &&
        mutant_evolution::possessed(*monster);
    if (player_flesh)
    {
        // Only one possessed flesh can produce audio at a time. Scope the
        // gate to its id and time; never mute footsteps of NPCs or other forms.
        // Near-simultaneous quadruped contacts are one audible gait beat.
        static std::atomic<u64> last_audible{0};
        const u32 now = Device.dwTimeGlobal;
        const u32 key = u32(object->ID()) + 1u;
        const u64 stamp = (u64(key) << 32) | now;
        u64 old = last_audible.load(std::memory_order_relaxed);
        u32 gap = 0xffffffffu;
        bool merge = false;
        do
        {
            gap = u32(old >> 32) == key ? now - u32(old) : 0xffffffffu;
            merge = gap < 90u;
            if (merge) break;
        } while (!last_audible.compare_exchange_weak(old, stamp, std::memory_order_relaxed));
        if (merge) return;
    }

    Fvector sound_pos = object->Position();
    sound_pos.y += 0.5;

    if (last_mtl_pair != mtl_pair || m_last_step_sound_played == u8(-1))
    {
        m_last_step_sound_played = u8(ucl_worker_random().randI(mtl_pair->StepSounds.size()));
        last_mtl_pair = mtl_pair;
    }
    else
    {
        u8 new_played = u8((m_last_step_sound_played + 1 + ucl_worker_random().randI(mtl_pair->StepSounds.size() - 1)) %
            mtl_pair->StepSounds.size());

        m_last_step_sound_played = new_played;
    }

    float vol = mutant_evolution::cat_step_volume(*object,(b_hud_mode) ? volume * psHUDStepSoundVolume : volume)*mutant_evolution::bloodsucker_noise_factor(object)*mutant_evolution::polter_step_factor(object);
    if (b_hud_mode)
        sound_pos.set(0, 0, 0);

    mtl_pair->StepSounds[m_last_step_sound_played].play_no_feedback(
        object, b_hud_mode ? sm_2D : 0, 0, &sound_pos, &vol);
    mutant_evolution::psy_dog_hear_step(*object,vol);
}
