////////////////////////////////////////////////////////////////////////////
//	Module 		: agent_memory_manager.cpp
//	Created 	: 24.05.2004
//  Modified 	: 14.01.2005
//	Author		: Dmitriy Iassenev
//	Description : Agent memory manager
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "sound_perception.h"
#include <tracy/Tracy.hpp>
#include "agent_memory_manager.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "xrAICore/Navigation/level_graph.h"
#include "entity_alive.h"
#include "memory_space_impl.h"

void CAgentMemoryManager::update()
{
    ZoneScopedN("CAgentMemoryManager::update");
    reset_memory_masks();
}
void CAgentMemoryManager::remove_links(IGameObject* object) {}
template <typename T>
IC void CAgentMemoryManager::reset_memory_masks(T& objects)
{
    typename T::iterator I = objects.begin();
    typename T::iterator E = objects.end();
    for (; I != E; ++I)
        if (object().member().combat_mask() & (*I).m_squad_mask.get())
        {
            const auto mask = I->m_squad_mask.get() | object().member().combat_mask();
            if (I->m_squad_mask.get() != mask)
            {
                I->m_squad_mask.assign(mask);
                SoundPerception::Changed(objects, *I);
            }
        }
}

void CAgentMemoryManager::reset_memory_masks()
{
    MemorySpace::note_candidate_write();
    reset_memory_masks(visibles());
    reset_memory_masks(sounds());
    reset_memory_masks(hits());
}

template <typename T>
IC void CAgentMemoryManager::update_memory_masks(const squad_mask_type& mask, T& objects)
{
    typename T::iterator I = objects.begin();
    typename T::iterator E = objects.end();
    for (; I != E; ++I)
    {
        squad_mask_type m = (*I).m_squad_mask.get();
        update_memory_mask(mask, m);
        if (I->m_squad_mask.get() != m)
        {
            I->m_squad_mask.assign(m);
            SoundPerception::Changed(objects, *I);
        }
    }
}

void CAgentMemoryManager::update_memory_masks(const squad_mask_type& mask)
{
    MemorySpace::note_candidate_write();
    update_memory_masks(mask, visibles());
    update_memory_masks(mask, sounds());
    update_memory_masks(mask, hits());

    VISIBLES::iterator I = visibles().begin();
    VISIBLES::iterator E = visibles().end();
    for (; I != E; ++I)
    {
        squad_mask_type m = (*I).m_visible.get();
        update_memory_mask(mask, m);
        if (I->m_visible.get() != m)
        {
            I->m_visible.assign(m);
            SoundPerception::Changed(visibles(), *I);
        }
    }
}

void CAgentMemoryManager::object_information(const IGameObject* object, u32& level_time, Fvector& position)
{
    {
        VISIBLES::const_iterator I = std::find(visibles().begin(), visibles().end(), object_id(object));
        if (visibles().end() != I)
        {
            level_time = (*I).m_last_level_time;
            position = (*I).m_object_params.m_position;
        }
    }

    {
        SOUNDS::const_iterator I = std::find(sounds().begin(), sounds().end(), object_id(object));
        if ((sounds().end() != I) && (level_time < (*I).m_last_level_time))
        {
            level_time = (*I).m_last_level_time;
            position = (*I).m_object_params.m_position;
        }
    }

    {
        HITS::const_iterator I = std::find(hits().begin(), hits().end(), object_id(object));
        if ((hits().end() != I) && (level_time < (*I).m_last_level_time))
        {
            level_time = (*I).m_last_level_time;
            position = (*I).m_object_params.m_position;
        }
    }
}
