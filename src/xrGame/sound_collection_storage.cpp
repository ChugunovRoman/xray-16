////////////////////////////////////////////////////////////////////////////
//	Module 		: sound_collection_storage.cpp
//	Created 	: 13.10.2005
//  Modified 	: 13.10.2005
//	Author		: Dmitriy Iassenev
//	Description : sound collection storage
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "sound_collection_storage.h"
#include "Common/object_broker.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

CSoundCollectionStorage* g_sound_collection_storage = 0;

size_t CSoundCollectionStorage::Hash::operator()(const CSoundCollectionParams& params) const noexcept
{
    // Same four fields as CSoundCollectionParams::operator==. Per-NPC data stays in CSoundPlayer.
    const std::hash<shared_str> hash;
    size_t result = hash(params.m_sound_player_prefix);
    result = result * 31 + hash(params.m_sound_prefix);
    result = result * 31 + params.m_max_count;
    return result * 31 + static_cast<size_t>(params.m_type);
}

CSoundCollectionStorage::~CSoundCollectionStorage() { delete_data(m_objects); }
const CSoundCollectionStorage::SOUND_COLLECTION_PAIR& CSoundCollectionStorage::object(
    const CSoundCollectionParams& params)
{
    const auto it = m_index.find(params);
    if (it != m_index.end())
    {
        PERF_INC(snd_collection_hit);
        return m_objects[it->second];
    }

    PERF_INC(snd_collection_miss);
    auto* collection = xr_new<CSoundCollection>(params);
    m_index.emplace(params, m_objects.size());
    return m_objects.emplace_back(params, collection);
}
