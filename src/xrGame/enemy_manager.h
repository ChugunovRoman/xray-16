////////////////////////////////////////////////////////////////////////////
//	Module 		: enemy_manager.h
//	Created 	: 30.12.2003
//  Modified 	: 30.12.2003
//	Author		: Dmitriy Iassenev
//	Description : Enemy manager
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "object_manager.h"
#include "entity_alive.h"
#include "CustomMonster.h"
#include "xrScriptEngine/script_callback_ex.h"

class CAI_Stalker;

class CEnemyManager : public CObjectManager<const CEntityAlive>
{
public:
    typedef CObjectManager<const CEntityAlive> inherited;
    typedef OBJECTS ENEMIES;
    typedef CScriptCallbackEx<bool> USEFULE_CALLBACK;

    struct SUsefulCallbackCacheEntry
    {
        ALife::_OBJECT_ID enemy_id;
        u32 timestamp;
        bool result;
    };

private:
    CCustomMonster* m_object;
    CAI_Stalker* m_stalker;
    float m_ignore_monster_threshold;
    float m_max_ignore_distance;
    mutable bool m_ready_to_save;
    u32 m_last_enemy_time;
    const CEntityAlive* m_last_enemy;
    USEFULE_CALLBACK m_useful_callback;
    mutable xr_vector<SUsefulCallbackCacheEntry> m_useful_callback_cache;
    bool m_enable_enemy_change;
    CEntityAlive const* m_smart_cover_enemy;

private:
    u32 m_last_enemy_change;
    u32 m_last_far_recheck{u32(-1)};

private:
    IC bool enemy_inertia(const CEntityAlive* previous_enemy) const;
    bool need_update(const bool& only_wounded) const;
    void process_wounded(bool& only_wounded);
    bool change_from_wounded(const CEntityAlive* current, const CEntityAlive* previous) const;
    void remove_wounded();
    void try_change_enemy();
    bool try_get_useful_callback_cache(ALife::_OBJECT_ID enemy_id, bool& result) const;
    void store_useful_callback_cache(ALife::_OBJECT_ID enemy_id, bool result) const;

protected:
    void on_enemy_change(const CEntityAlive* previous_enemy);
    bool expedient(const CEntityAlive* object) const;

public:
    CEnemyManager(CCustomMonster* object);
    virtual void reload(LPCSTR section);
    virtual bool useful(const CEntityAlive* object) const;
    virtual bool is_useful(const CEntityAlive* object) const;
    virtual float evaluate(const CEntityAlive* object) const;
    virtual float do_evaluate(const CEntityAlive* object) const;
    virtual void update();
    virtual void set_ready_to_save();
    IC u32 last_enemy_time() const;
    IC const CEntityAlive* last_enemy() const;
    IC USEFULE_CALLBACK& useful_callback();
    void set_useful_callback(const luabind::object& functor);
    void set_useful_callback(const luabind::object& functor, const luabind::object& object);
    void clear_useful_callback();
    void clear_useful_callback_cache();
    void remove_links(IGameObject* object);
    // R1 (32-frame-spikes.md): remove_links for every object of the batch, in one pass
    void remove_links_batch(const struct RelcaseBatch& batch);

public:
    void ignore_monster_threshold(const float& ignore_monster_threshold);
    void restore_ignore_monster_threshold();
    float ignore_monster_threshold() const;
    void max_ignore_monster_distance(const float& max_ignore_monster_distance);
    void restore_max_ignore_monster_distance();
    float max_ignore_monster_distance() const;

public:
    void wounded(const CEntityAlive* wounded_enemy);
    IC const CEntityAlive* wounded() const;
    IC CEntityAlive const* selected() const;
    IC void set_enemy(CEntityAlive const* enemy);
    IC void invalidate_enemy();

public:
    IC void enable_enemy_change(const bool& value);
    IC bool enable_enemy_change() const;
};

#include "enemy_manager_inline.h"
