////////////////////////////////////////////////////////////////////////////
//	Module 		: stalker_combat_planner.h
//	Created 	: 25.03.2004
//  Modified 	: 27.09.2004
//	Author		: Dmitriy Iassenev
//	Description : Stalker combat planner
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "action_planner_action_script.h"

class CAI_Stalker;
struct SHit;
class CEntityAlive;

namespace npc_fists
{
void orient(CAI_Stalker& npc);
bool urgent(CAI_Stalker& npc);
bool deliver(CEntityAlive& target, SHit& hit, bool elbow = false);
void mark_block(const SHit& hit);
void cancel_contact(const SHit* hit);
pcstr motion(CAI_Stalker& npc, float& speed);
void block(CAI_Stalker& npc, SHit& hit);
}

class CStalkerCombatPlanner : public CActionPlannerActionScript<CAI_Stalker>
{
public:
    enum
    {
        POST_COMBAT_WAIT_INTERVAL = 3000,
    };

private:
    typedef CActionPlannerActionScript<CAI_Stalker> inherited;

private:
    u32 m_last_level_time;
    u16 m_last_enemy_id;
    bool m_last_wounded;
    Fvector m_move_stall_pos;
    u32 m_move_stall_since;
    u32 m_move_stall_seen;
    u32 m_move_stall_hold_until;

protected:
    void add_evaluators();
    void add_actions();

public:
    void on_best_cover_changed(const CCoverPoint* new_cover, const CCoverPoint* old_cover);

public:
    CStalkerCombatPlanner(CAI_Stalker* object = 0, LPCSTR action_name = "");
    virtual ~CStalkerCombatPlanner();
    virtual void setup(CAI_Stalker* object, CPropertyStorage* storage);
    virtual void update();
    virtual void initialize();
    virtual void execute();
    virtual void finalize();
    virtual void save(NET_Packet& packet);
    virtual void load(IReader& packet);
};
