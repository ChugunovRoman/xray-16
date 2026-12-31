#pragma once
#include "step_manager_defs.h"
#include "xrSound/Sound.h"

class CEntityAlive;
class CBlend;
struct SGameMtlPair;
class CStepManager
{
    u8 m_legs_count;

    STEPS_MAP m_steps_map;
    SStepInfo m_step_info;

    CEntityAlive* m_object;

    u16 m_foot_bones[MAX_LEGS_COUNT];
    CBlend* m_blend;
    float m_previous_anim_phase = -1.f;
    struct material_sound
    {
        u8 m_last_step_sound_played;
        SGameMtlPair* last_mtl_pair;
        ref_sound giant_step;
        material_sound() : m_last_step_sound_played(u8(-1)), last_mtl_pair(0) {}
        void play_next(SGameMtlPair* mtl_pair, CEntityAlive* object, float volume, bool b_hud_mode);
    } m_step_sound;

    u32 m_time_anim_started;

public:
    CStepManager();
    virtual ~CStepManager();

    // init on construction
    virtual IFactoryObject* _construct();
    virtual void reload(LPCSTR section);

    // call on set animation
    void on_animation_start(MotionID motion_id, CBlend* blend);
    // call on updateCL
    void update(bool b_hud_view);
    // 28-plan.md S5 fixes (-ucl_workers 1): the owner's half of the step effects of a worker UpdateCL, applied in the
    // drain at the object's position (ucl_event_step). legs_mask: the legs whose step time came in that frame.
    void apply_worker_step(u32 legs_mask, bool b_hud_view);

    // process event
    virtual void event_on_step() {}
protected:
    Fvector get_foot_position(ELegType leg_type);
    virtual bool is_on_ground() { return true; }
private:
    void reload_foot_bones();
    void load_foot_bones(CInifile::Sect& data);

    float get_blend_time();
};
