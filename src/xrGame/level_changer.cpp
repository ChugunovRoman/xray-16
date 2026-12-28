////////////////////////////////////////////////////////////////////////////
//	Module 		: level_changer.cpp
//	Created 	: 10.07.2003
//  Modified 	: 10.07.2003
//	Author		: Dmitriy Iassenev
//	Description : Level change object
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "level_changer.h"
#include "Hit.h"
#include "Actor.h"
#include "CustomMonster.h"
#include "MutantEvolution.h"
#include "CommandMode.h"
#include "xrServer_Objects_ALife.h"
#include "Level.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "ai_space.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrAICore/Navigation/game_level_cross_table.h"
#include "xrNetServer/NET_Messages.h"

#include "UIGameSP.h"
#include "xrEngine/xr_collide_form.h"

xr_vector<CLevelChanger*> g_lchangers;

CLevelChanger::~CLevelChanger() {}
void CLevelChanger::Center(Fvector& C) const { XFORM().transform_tiny(C, GetCForm()->getSphere().P); }
float CLevelChanger::Radius() const { return GetCForm()->getRadius(); }
void CLevelChanger::net_Destroy()
{
    inherited::net_Destroy();
    xr_vector<CLevelChanger*>::iterator it = std::find(g_lchangers.begin(), g_lchangers.end(), this);
    if (it != g_lchangers.end())
        g_lchangers.erase(it);
}
#define DEF_INVITATION "level_changer_invitation"

bool CLevelChanger::net_Spawn(CSE_Abstract* DC)
{
    m_entrance_time = 0;
    m_b_enabled = true;
    m_invite_str = DEF_INVITATION;
    CCF_Shape* l_pShape = xr_new<CCF_Shape>(this);
    SetCForm(l_pShape);

    CSE_Abstract* l_tpAbstract = (CSE_Abstract*)(DC);
    CSE_ALifeLevelChanger* l_tpALifeLevelChanger = smart_cast<CSE_ALifeLevelChanger*>(l_tpAbstract);
    R_ASSERT(l_tpALifeLevelChanger);

    m_game_vertex_id = l_tpALifeLevelChanger->m_tNextGraphID;
    m_level_vertex_id = l_tpALifeLevelChanger->m_dwNextNodeID;
    m_position = l_tpALifeLevelChanger->m_tNextPosition;
    m_angles = l_tpALifeLevelChanger->m_tAngles;

    m_bSilentMode = !!l_tpALifeLevelChanger->m_bSilentMode;
    if (ai().get_level_graph())
    {
        // XXX: this information should be computed in xrAI
        ai_location().level_vertex(ai().level_graph().vertex(u32(-1), Position()));
        ai_location().game_vertex(ai().cross_table().vertex(ai_location().level_vertex_id()).game_vertex_id());
    }

    feel_touch.clear();

    for (auto& S : l_tpALifeLevelChanger->shapes)
    {
        switch (S.type)
        {
        case 0:
        {
            l_pShape->add_sphere(S.data.sphere);
            break;
        }
        case 1:
        {
            l_pShape->add_box(S.data.box);
            break;
        }
        }
    }

    BOOL bOk = inherited::net_Spawn(DC);
    if (bOk)
    {
        l_pShape->ComputeBounds();
        Fvector P;
        XFORM().transform_tiny(P, GetCForm()->getSphere().P);
        setEnabled(TRUE);
    }
    g_lchangers.push_back(this);
    return (bOk);
}

void CLevelChanger::shedule_Update(u32 dt)
{
    inherited::shedule_Update(dt);

    if (command_mode::active())
    {
        // Test the camera point against the authored three-dimensional volume.
        // The technical actor's sphere must not activate a transition above it.
        const Fvector camera = command_mode::camera_position();
        bool inside = false;
        for (const auto& shape : static_cast<CCF_Shape*>(GetCForm())->Shapes())
        {
            if (shape.type == 0)
            {
                Fvector center;
                XFORM().transform_tiny(center, shape.data.sphere.P);
                inside = camera.distance_to_sqr(center) <= shape.data.sphere.R * shape.data.sphere.R;
            }
            else if (shape.type == 1)
            {
                Fmatrix box, inverse;
                box.mul_43(XFORM(), shape.data.box);
                inverse.invert(box);
                Fvector local;
                inverse.transform_tiny(local, camera);
                inside = std::abs(local.x) <= .5f && std::abs(local.y) <= .5f && std::abs(local.z) <= .5f;
            }
            if (inside)
                break;
        }
        if (command_mode::transition_edge(ID(), inside) && m_b_enabled)
        {
            if (auto* ui = smart_cast<CUIGameSP*>(CurrentGameUI()))
            {
                Fvector position{0.f, 0.f, 0.f}, rotation{0.f, 0.f, 0.f};
                ui->ChangeLevel(m_game_vertex_id, m_level_vertex_id, m_position, m_angles,
                    position, rotation, false, m_invite_str, m_b_enabled);
            }
        }
        return;
    }

    const Fsphere& s = GetCForm()->getSphere();
    Fvector P;
    XFORM().transform_tiny(P, s.P);
    feel_touch_update(P, s.R);

    update_actor_invitation();
}
#include "xrAICore/Navigation/PatrolPath/patrol_path.h"
#include "xrAICore/Navigation/PatrolPath/patrol_path_storage.h"

namespace
{
bool can_enter(IGameObject* object)
{
    if (command_mode::active())
        return false;
    if (mutant_evolution::prepared())
    {
        auto* body = smart_cast<CCustomMonster*>(object);
        return body && mutant_evolution::possessed(*body) && mutant_evolution::can_change_level();
    }
    auto* actor = smart_cast<CActor*>(object);
    return actor && actor->g_Alive();
}
}

void CLevelChanger::feel_touch_new(IGameObject* tpObject)
{
    if (!can_enter(tpObject))
        return;

    if (m_bSilentMode)
    {
        if (m_b_enabled)
        {
            NET_Packet p;
            p.w_begin(M_CHANGE_LEVEL);
            p.w(&m_game_vertex_id, sizeof(m_game_vertex_id));
            p.w(&m_level_vertex_id, sizeof(m_level_vertex_id));
            p.w_vec3(m_position);
            p.w_vec3(m_angles);
            Level().Send(p, net_flags(TRUE));
        }
        return;
    }
    Fvector p, r;
    bool b = get_reject_pos(p, r) && !mutant_evolution::prepared();
    CUIGameSP* pGameSP = smart_cast<CUIGameSP*>(CurrentGameUI());
    if (pGameSP)
        pGameSP->ChangeLevel(
            m_game_vertex_id, m_level_vertex_id, m_position, m_angles, p, r, b, m_invite_str, m_b_enabled);

    m_entrance_time = Device.fTimeGlobal;
}

bool CLevelChanger::get_reject_pos(Fvector& p, Fvector& r)
{
    p.set(0, 0, 0);
    r.set(0, 0, 0);
    //--		db.actor:set_actor_position(patrol("t_way"):point(0))
    //--		local dir = patrol("t_look"):point(0):sub(patrol("t_way"):point(0))
    //--		db.actor:set_actor_direction(-dir:getH())

    if (m_ini_file && m_ini_file->section_exist("pt_move_if_reject"))
    {
        LPCSTR p_name = m_ini_file->r_string("pt_move_if_reject", "path");
        // The path named here can be missing from all.spawn (e.g. mar_level_changer_south_to_esc ->
        // mar_fromlc_esc_south_reject): VERIFY is compiled out in release and vertex() on nullptr crashes.
        // Without a valid 2-point path, return false so "Cancel" simply closes the dialog.
        const CPatrolPath* patrol_path = ai().patrol_paths().path(p_name, true);
        const auto* first = patrol_path ? patrol_path->vertex(0) : nullptr;
        const auto* second = patrol_path ? patrol_path->vertex(1) : nullptr;
        if (!first || !second)
        {
            Msg("! level changer [%s]: pt_move_if_reject path [%s] %s", cName().c_str(), p_name,
                patrol_path ? "has fewer than two points" : "does not exist");
            return false;
        }

        const CPatrolPoint* pt;
        pt = &first->data();
        p = pt->position();

        Fvector tmp;
        pt = &second->data();
        tmp.sub(pt->position(), p);
        tmp.getHP(r.y, r.x);
        return true;
    }
    return false;
}

bool CLevelChanger::feel_touch_contact(IGameObject* object)
{
    return can_enter(object) && static_cast<CCF_Shape*>(GetCForm())->Contact(object);
}

void CLevelChanger::update_actor_invitation()
{
    if (m_bSilentMode)
        return;
    xr_vector<IGameObject*>::iterator it = feel_touch.begin();
    xr_vector<IGameObject*>::iterator it_e = feel_touch.end();

    for (; it != it_e; ++it)
    {
        if (!can_enter(*it))
            continue;

        if (m_entrance_time + 5.0f < Device.fTimeGlobal)
        {
            CUIGameSP* pGameSP = smart_cast<CUIGameSP*>(CurrentGameUI());
            Fvector p, r;
            bool b = get_reject_pos(p, r) && !mutant_evolution::prepared();

            if (pGameSP)
                pGameSP->ChangeLevel(
                    m_game_vertex_id, m_level_vertex_id, m_position, m_angles, p, r, b, m_invite_str, m_b_enabled);

            m_entrance_time = Device.fTimeGlobal;
        }
    }
}

void CLevelChanger::save(NET_Packet& output_packet)
{
    inherited::save(output_packet);
    output_packet.w_stringZ(m_invite_str);
    output_packet.w_u8(m_b_enabled ? 1 : 0);
}

void CLevelChanger::load(IReader& input_packet)
{
    inherited::load(input_packet);
    input_packet.r_stringZ(m_invite_str);
    m_b_enabled = !!input_packet.r_u8();
}

bool CLevelChanger::net_SaveRelevant()
{
    if (!m_b_enabled || m_invite_str != DEF_INVITATION)
        return TRUE;
    else
        return inherited::net_SaveRelevant();
}
