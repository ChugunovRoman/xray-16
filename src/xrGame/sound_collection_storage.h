////////////////////////////////////////////////////////////////////////////
//	Module 		: sound_collection_storage.h
//	Created 	: 13.10.2005
//  Modified 	: 13.10.2005
//	Author		: Dmitriy Iassenev
//	Description : sound collection storage
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "sound_player.h"
#include "xrCommon/xr_unordered_map.h"

class CSoundCollectionStorage
{
public:
    typedef CSoundPlayer::CSoundCollectionParams CSoundCollectionParams;
    typedef CSoundPlayer::CSoundCollection CSoundCollection;
    typedef std::pair<CSoundCollectionParams, CSoundCollection*> SOUND_COLLECTION_PAIR;
    typedef xr_vector<SOUND_COLLECTION_PAIR> OBJECTS;

private:
    struct Hash
    {
        size_t operator()(const CSoundCollectionParams& params) const noexcept;
    };
    OBJECTS m_objects;
    // Keep ownership and teardown order in m_objects. Indices survive vector reallocations.
    xr_unordered_map<CSoundCollectionParams, size_t, Hash> m_index;

public:
    virtual ~CSoundCollectionStorage();
    const SOUND_COLLECTION_PAIR& object(const CSoundCollectionParams& params);
};

extern CSoundCollectionStorage* g_sound_collection_storage;

IC CSoundCollectionStorage& sound_collection_storage();

#include "sound_collection_storage_inline.h"
