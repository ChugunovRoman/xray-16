////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_stalker_feel.cpp
//	Created 	: 25.02.2003
//  Modified 	: 25.02.2003
//	Author		: Dmitriy Iassenev
//	Description : Feelings for monster "Stalker"
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "ai_stalker.h"
#include "MutantEvolution.h"
#include "Actor.h"
#include "Inventory.h"
#include "Weapon.h"
#include "inventory_item.h"
#include "memory_manager.h"
#include "visual_memory_manager.h"
#include "enemy_manager.h"
#include "Missile.h"
#include "Grenade.h"
#include "Explosive.h"
#include "sight_manager.h"
#include "stalker_movement_manager_smart_cover.h"
#include "stalker_animation_manager.h"

#ifdef DEBUG
#include "ai_debug.h"
extern Flags32 psAI_Flags;
#endif // DEBUG

bool CAI_Stalker::feel_vision_isRelevant(IGameObject* O)
{
    if (!g_Alive() || !O)
        return false;
    // 45-engine-ai-audit.md, F12: an entity is relevant without the second cast (both casts only read; the inventory
    // item one is asked only when the first gave nothing) - ~4000 objects a frame go through here
    if (smart_cast<CEntityAlive*>(O))
        return (true);
    if (!smart_cast<CInventoryItem*>(O))
        return (false);
    // While actively engaged in combat with a weapon, skip non-explosive dropped inventory items
    // so they cannot starve the per-NPC vision ray budget. Grenades/missiles/explosives stay relevant!
    if (memory().enemy().selected() != nullptr && m_best_item_to_kill != nullptr)
    {
        if (smart_cast<CMissile*>(O) || smart_cast<CGrenade*>(O) || smart_cast<CExplosive*>(O))
            return (true);
        return (false);
    }
    //	if (E && (E->g_Team() == g_Team()))			return false;
    return (true);
}

void CAI_Stalker::renderable_Render(u32 context_id, IRenderable* root)
{
    if (mutant_evolution::hide_body(*this) && g_Alive())
        return;
    inherited::renderable_Render(context_id, root);
    if (mutant_evolution::controlled_stalker(*this) && g_actor &&
        mutant_evolution::weapon_body(*g_actor) == this)
    {
        // The host holds the actor-owned HUD gun; its other inventory must not draw a second weapon.
        auto* weapon = smart_cast<CWeapon*>(g_actor->inventory().ActiveItem());
        if (weapon && weapon->H_Parent() == g_actor)
            weapon->renderable_Render(context_id, root);
    }
    else
        CInventoryOwner::renderable_Render(context_id, root);

#ifdef DEBUG
    if (g_Alive())
    {
        if (psAI_Flags.test(aiAnimationStats))
            animation().add_animation_stats();
    }
#endif // DEBUG
}

void CAI_Stalker::Exec_Look(float dt)
{
    if (!mutant_evolution::controlled_stalker(*this))
        sight().Exec_Look(dt);
}
bool CAI_Stalker::bfCheckForNodeVisibility(u32 dwNodeID, bool bIfRayPick)
{
    return (memory().visual().visible(dwNodeID, movement().m_head.current.yaw, ffGetFov()));
}

bool CAI_Stalker::feel_touch_contact(IGameObject* O)
{
    if (!m_take_items_enabled && smart_cast<CInventoryItem*>(O))
        return (false);

    if (O == this)
        return (false);

    if (!inherited::feel_touch_contact(O))
        return (false);

    CGameObject* game_object = smart_cast<CGameObject*>(O);
    if (!game_object)
        return (false);

    return (game_object->feel_touch_on_contact(this));
}

bool CAI_Stalker::feel_touch_on_contact(IGameObject* O)
{
    VERIFY(O != this);

    if ((O->GetSpatialData().type | STYPE_VISIBLEFORAI) != O->GetSpatialData().type)
        return (false);

    return (inherited::feel_touch_on_contact(O));
}

void CAI_Stalker::feel_touch_delete(IGameObject* O)
{
    ignored_touched_objects_type::iterator i =
        std::find(m_ignored_touched_objects.begin(), m_ignored_touched_objects.end(), O);
    if (i == m_ignored_touched_objects.end())
        return;

    m_ignored_touched_objects.erase(i);
}
