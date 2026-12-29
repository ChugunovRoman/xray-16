////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_stalker_cover.cpp
//	Created 	: 25.04.2006
//  Modified 	: 25.04.2006
//	Author		: Dmitriy Iassenev
//	Description :
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "ai_stalker.h"
#include "ai_stalker_space.h"
#include "cover_point.h"
#include "cover_evaluators.h"
#include "ai_space.h"
#include "cover_manager.h"
#include "stalker_movement_restriction.h"
#include "xrAICore/Navigation/level_graph.h"
#include "inventory_item.h"
#include "agent_member_manager.h"
#include "memory_manager.h"
#include "enemy_manager.h"
#include "danger_manager.h"
#include "stalker_movement_manager_smart_cover.h"
#include "smart_cover.h"
#include "smart_cover_planner_target_selector.h"
#include "smart_cover_animation_planner.h"
#include "script_game_object.h"
#include "stalker_decision_space.h"
#include "Weapon.h"
#include "performance_cvars.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include <tracy/Tracy.hpp>

extern const float MIN_SUITABLE_ENEMY_DISTANCE = 5.f;

// K7 (plans/optimization_mt/26-framemove-game-next.md, 1-C). The inertia of m_ce_best works (vanilla broke it):
// best_cover_value uses its own evaluator (it no longer resets the pick of the last scan), the inertia radius is that
// of the last real scan, a cover that failed the checks (too close, worse by 1, no loophole) or a danger / restriction
// change forces a real scan, and an inertia answer is taken only for the current cover that still passes the checks
// against the current threat. A search that found no cover is not repeated for npc_cover_none_hold_ms (saved,
// console_commands.cpp; 0 = no hold) while the stalker stays within COVER_NONE_HOLD_MOVE m and the threat within
// COVER_NONE_HOLD_THREAT_MOVE m of where they were.
int npc_cover_none_hold_ms = 2500;

// 26-framemove-game-next.md, scheduler overrun. Temporary A/B switch, not saved, 0 = as before. > 0 - the cover
// searches of best_cover (the scans of a stalker that has no cover) of one frame stop once they took this many us
// together: a stalker without a cover that comes after that gets "no cover" for this update (what ~85 % of the searches
// in a crowd find anyway: the action holds the place, affect_cover) and searches again on its next update. The first
// search of a frame always runs; a stalker whose cover failed the checks or was dropped by an event (restrictions,
// enemy change) and a stalker with a selected danger (a grenade: HideFromGrenade, the danger planner) always search.
int npc_cover_scan_frame_budget_us = 1500; // a tunable, not saved (the default since 2026-10-16, 41-cvar-cleanup.md)

namespace
{
constexpr float COVER_NONE_HOLD_MOVE = 2.f;
constexpr float COVER_NONE_HOLD_THREAT_MOVE = 5.f;

// The cover search time of the current frame (npc_cover_scan_frame_budget_us). Only the Game thread (the scheduler
// pass) calls best_cover
u32 s_cover_scan_frame = u32(-1);
u64 s_cover_scan_frame_ns = 0;

bool cover_scan_frame_budget_spent()
{
    if (npc_cover_scan_frame_budget_us <= 0)
        return false;
    if (s_cover_scan_frame != Device.dwFrame)
    {
        s_cover_scan_frame = Device.dwFrame;
        s_cover_scan_frame_ns = 0;
    }
    return s_cover_scan_frame_ns >= u64(npc_cover_scan_frame_budget_us) * 1000ull;
}

struct cover_scan_frame_timer
{
    CTimer m_timer;
    bool m_on;
    cover_scan_frame_timer() : m_on(npc_cover_scan_frame_budget_us > 0)
    {
        if (m_on)
            m_timer.Start();
    }
    ~cover_scan_frame_timer()
    {
        if (!m_on)
            return;
        if (s_cover_scan_frame != Device.dwFrame)
        {
            s_cover_scan_frame = Device.dwFrame;
            s_cover_scan_frame_ns = 0;
        }
        s_cover_scan_frame_ns += m_timer.GetElapsed_ns();
    }
};

struct cover_find_eval_budget_guard
{
    u32 m_saved{};
    explicit cover_find_eval_budget_guard(int per_find_total)
    {
        m_saved = g_npc_perf_cover_find_eval_budget_remaining;
        if (per_find_total > 0)
            g_npc_perf_cover_find_eval_budget_remaining = static_cast<u32>(per_find_total);
        else
            g_npc_perf_cover_find_eval_budget_remaining = u32(-1);
    }
    ~cover_find_eval_budget_guard() { g_npc_perf_cover_find_eval_budget_remaining = m_saved; }
};
} // namespace

#ifdef _DEBUG
static int g_advance_search_count = 0;
static int g_near_cover_search_count = 0;
static int g_far_cover_search_count = 0;
#endif // _DEBUG

void CAI_Stalker::remove_cover_links(const RelcaseBatch& batch)
{
    const auto released = [&batch](const CCoverPoint* point)
    {
        return point && point->m_is_smart_cover &&
            batch.contains(&static_cast<const smart_cover::cover*>(point)->get_object());
    };

    // Only the best-cover evaluator accepts smart points.
    if (m_ce_best)
        m_ce_best->remove_links(batch);
    if (released(m_best_cover_advance_cover))
        m_best_cover_advance_cover = nullptr;
    if (g_Alive())
    {
        if (auto* order = agent_manager().member().get_member(ID()); order && released(order->cover()))
            order->cover(nullptr);
    }
    if (released(m_best_cover))
    {
        const auto* previous = m_best_cover;
        m_best_cover = nullptr;
        m_best_cover_actual = false;
        m_best_cover_can_try_advance = false;
        m_best_cover_value = flt_max;
        m_cover_none_time = 0;
        on_best_cover_changed(nullptr, previous);
    }
}

void CAI_Stalker::subscribe_on_best_cover_changed(const on_best_cover_changed_delegate& delegate)
{
    VERIFY(m_cover_delegates.end() == std::find(m_cover_delegates.begin(), m_cover_delegates.end(), delegate));
    m_cover_delegates.push_back(delegate);
}

void CAI_Stalker::unsubscribe_on_best_cover_changed(const on_best_cover_changed_delegate& delegate)
{
    cover_delegates::iterator I = std::find(m_cover_delegates.begin(), m_cover_delegates.end(), delegate);
    VERIFY(I != m_cover_delegates.end());
    m_cover_delegates.erase(I);
}

void CAI_Stalker::on_best_cover_changed(const CCoverPoint* new_cover, const CCoverPoint* old_cover)
{
#if 0
	if (new_cover) {
		if (!new_cover->m_is_smart_cover)
			Msg							("[%6d][%s], now it is cover", Device.dwTimeGlobal, cName().c_str());
		else
			Msg							(
				"[%6d][%s], now it is smart cover %s",
				Device.dwTimeGlobal,
				cName().c_str(),
				static_cast<smart_cover::cover const *>(new_cover)->object().cName().c_str()
			);
	}
#endif

    cover_delegates::const_iterator I = m_cover_delegates.begin();
    cover_delegates::const_iterator E = m_cover_delegates.end();
    for (; I != E; ++I)
        (*I)(new_cover, old_cover);
}

void CAI_Stalker::compute_enemy_distances(
    const CInventoryItem* best_item, float& minimum_enemy_distance, float& maximum_enemy_distance)
{
    minimum_enemy_distance = MIN_SUITABLE_ENEMY_DISTANCE;
    maximum_enemy_distance = 170.f;

    if (!best_item)
        return;

    const int weapon_type = best_item->object().ef_weapon_type();
    switch (StalkerSpace::convert_weapon_type(weapon_type))
    {
    case StalkerSpace::WeaponTypes::Pistol:
        minimum_enemy_distance = 6.f;
        maximum_enemy_distance = 18.f;
        break;

    case StalkerSpace::WeaponTypes::Shotgun:
        minimum_enemy_distance = 5.f;
        maximum_enemy_distance = 16.f;
        break;

    case StalkerSpace::WeaponTypes::SniperRifle:
        minimum_enemy_distance = 20.f;
        break;

    default:
        minimum_enemy_distance = 8.f;
        maximum_enemy_distance = 30.f;
        break;
    }

    minimum_enemy_distance = std::min(minimum_enemy_distance, maximum_enemy_distance);
    maximum_enemy_distance = std::max(minimum_enemy_distance, maximum_enemy_distance);
}

const CCoverPoint* CAI_Stalker::find_best_cover(const Fvector& position_to_cover_from)
{
    ZoneNamedN(___tracy_sk_find_cover, "stalker_cover/find_best_cover", true);
    PERF_SCOPE(stk_cover_find); // 24-critical-path.md, M8 (nested in stalker/cover/best)
    cover_find_eval_budget_guard const budget_guard(npc_perf_cover_find_eval_budget_total);
#ifdef _DEBUG
//	Msg									("* [%6d][%s] search for new cover performed",Device.dwTimeGlobal,*cName());
#endif
#ifdef _DEBUG
    ++g_near_cover_search_count;
#endif
    // 45-engine-ai-audit.md, N12: one best_weapon() call instead of four (each one runs update_best_item_info)
    CInventoryItem* const best_item = best_weapon();
    float minimum_enemy_distance, maximum_enemy_distance;
    compute_enemy_distances(best_item, minimum_enemy_distance, maximum_enemy_distance);

    if (!best_item)
        m_ce_best->can_use_smart_covers(false);
    else
    {
        CWeapon* weapon = smart_cast<CWeapon*>(best_item);
        if (!weapon)
            m_ce_best->can_use_smart_covers(false);
        else
        {
            if (weapon->BaseSlot() != INV_SLOT_3)
                m_ce_best->can_use_smart_covers(false);
            else
                m_ce_best->can_use_smart_covers(true);
        }
    }

    // Vanilla first took the best cover within 10 m and searched 30 m only if there was none. Only the 30 m search is
    // done now: the best cover within 30 m (it may be farther than a 10 m one), without walking the near covers twice.
#ifdef _DEBUG
    ++g_far_cover_search_count;
#endif
    m_ce_best->setup(position_to_cover_from, minimum_enemy_distance, maximum_enemy_distance, minimum_enemy_distance);
    const CCoverPoint* point = nullptr;
    {
        ZoneNamedN(___tracy_sk_find_r30, "stalker_cover/find_cover_r30", true);
        point = ai().cover_manager().best_cover(Position(), 30.f, *m_ce_best, CStalkerMovementRestrictor(this, true));
    }
    return (point);
}

float CAI_Stalker::best_cover_value(const Fvector& position_to_cover_from)
{
    ZoneNamedN(___tracy_sk_bcv, "stalker_cover/best_cover_value", true);
    PERF_SCOPE(stk_cover_value); // 24-critical-path.md, M8 (mostly nested in stalker/cover/best)
    // K7: an evaluator of its own - the shared m_ce_best keeps the pick of its last scan for the inertia
    // (vanilla re-initialized it here and left the pick to the value check: the current cover or nothing)
    CCoverEvaluatorBest evaluator(&movement().restrictions());
    evaluator.can_use_smart_covers(m_ce_best->can_use_smart_covers());
    evaluator.use_smart_covers_only(m_ce_best->use_smart_covers_only());
    evaluator.setup(position_to_cover_from, MIN_SUITABLE_ENEMY_DISTANCE, 170.f, MIN_SUITABLE_ENEMY_DISTANCE);
    evaluator.initialize(Position(), true);
    evaluator.evaluate(m_best_cover, CStalkerMovementRestrictor(this, true).weight(m_best_cover));
    return (evaluator.best_value());
}

void CAI_Stalker::best_cover_can_try_advance()
{
    if (!m_best_cover_actual)
        return;

    if (m_best_cover_advance_cover == m_best_cover)
        return;

    m_best_cover_can_try_advance = true;
}

// The checks of the current cover against the threat (moved out of update_best_cover_actuality; K7 also runs them on an
// inertia answer). A failed check also drops the inertia of m_ce_best, so the next search really scans instead of
// handing the same cover back (vanilla did that only for a smart cover without a loophole).
bool CAI_Stalker::best_cover_still_good(const Fvector& position_to_cover_from)
{
    VERIFY(m_best_cover);
    if (m_best_cover->m_is_smart_cover)
    {
        float value;
        smart_cover::cover const* cover = static_cast<smart_cover::cover const*>(m_best_cover);
        smart_cover::loophole* loophole = cover->best_loophole(
            position_to_cover_from, value, false, movement().current_params().cover() == m_best_cover);
        if (!loophole)
        {
            m_ce_best->invalidate();
            return (false);
        }
    }

    // the enemy is too close to the cover
    if (m_best_cover->position().distance_to_sqr(position_to_cover_from) < _sqr(MIN_SUITABLE_ENEMY_DISTANCE))
    {
        m_ce_best->invalidate();
        return (false);
    }

    // the cover became too bad
    float cover_value = best_cover_value(position_to_cover_from);
    if (cover_value >= m_best_cover_value + 1.f)
    {
        m_ce_best->invalidate();
        return (false);
    }

    return (true);
}

void CAI_Stalker::update_best_cover_actuality(const Fvector& position_to_cover_from)
{
    if (!m_best_cover_actual)
        return;

    if (!m_best_cover)
    {
        m_best_cover_actual = false;
        return;
    }

    if (!best_cover_still_good(position_to_cover_from))
    {
        m_best_cover_actual = false;
        return;
    }

    //	if (cover_value >= 1.5f*m_best_cover_value) {
    //		m_best_cover_actual				= false;
    //		Msg								("* [%6d][%s] cover became too bad2",Device.dwTimeGlobal,*cName());
    //		return;
    //	}

    if (false) //! m_best_cover_can_try_advance)
        return;

    if (m_best_cover_advance_cover == m_best_cover)
        return;

    m_best_cover_advance_cover = m_best_cover;
    m_best_cover_can_try_advance = false;

#ifdef _DEBUG
//	Msg									("* [%6d][%s] advance search performed",Device.dwTimeGlobal,*cName());
#endif
#ifdef _DEBUG
    ++g_advance_search_count;
#endif
    m_ce_best->setup(position_to_cover_from, MIN_SUITABLE_ENEMY_DISTANCE, 170.f, MIN_SUITABLE_ENEMY_DISTANCE);
    {
        ZoneNamedN(___tracy_sk_adv, "stalker_cover/advance_research", true);
        const u32 scans_before = m_ce_best->scan_count();
        const CCoverPoint* advanced =
            ai().cover_manager().best_cover(Position(), 10.f, *m_ce_best, CStalkerMovementRestrictor(this, true));
        // K7: an inertia answer keeps the current cover (vanilla got the same, the value check had just put it into
        // m_ce_best; now m_ce_best holds the pick of its last scan, which may be of a danger search)
        if (m_ce_best->scan_count() == scans_before)
            advanced = m_best_cover;
        m_best_cover = advanced;
    }
}

const CCoverPoint* CAI_Stalker::best_cover(const Fvector& position_to_cover_from)
{
    ZoneNamedN(___tracy_sk_bc, "stalker_cover/best_cover", true);
    ZoneTextVF(___tracy_sk_bc, "%s", cName().c_str());
    PERF_SCOPE(stk_cover_best); // 24-critical-path.md, M8
    //	shared_str const					&cover_id = movement().current_params().cover_id();
    //	if (cover_id != "")
    //		return							(ai().cover_manager().smart_cover(cover_id));

    const bool was_actual = m_best_cover_actual;
    update_best_cover_actuality(position_to_cover_from);

    if (m_best_cover_actual)
    {
        ZoneNamedN(___tracy_sk_bc_cached, "stalker_cover/best_cover_cached", true);
        CMemberOrder* member_order = agent_manager().member().get_member(ID());
        if (member_order)
            member_order->cover(m_best_cover);
        return (m_best_cover);
    }

    // K7 metrics: why the search (no cover / the cover failed the checks / an event dropped it)
    if (!m_best_cover)
        PERF_INC(stk_cover_why_none);
    else if (was_actual)
        PERF_INC(stk_cover_why_bad);
    else
        PERF_INC(stk_cover_why_event);

    if (!m_best_cover && m_cover_none_time &&
        (Device.dwTimeGlobal < m_cover_none_time + u32(npc_cover_none_hold_ms)) &&
        (Position().distance_to_sqr(m_cover_none_position) <= _sqr(COVER_NONE_HOLD_MOVE)) &&
        (position_to_cover_from.distance_to_sqr(m_cover_none_threat) <= _sqr(COVER_NONE_HOLD_THREAT_MOVE)))
    {
        // K7: nothing was found from here against this threat a moment ago - no new search yet
        PERF_INC(stk_cover_none_hold);
        CMemberOrder* member_order = agent_manager().member().get_member(ID());
        if (member_order)
            member_order->cover(nullptr);
        return (nullptr);
    }

    if (!m_best_cover && !memory().danger().selected() && cover_scan_frame_budget_spent())
    {
        // the cover searches of this frame are over budget (npc_cover_scan_frame_budget_us): no cover this update,
        // m_best_cover_actual stays false - the next update searches
        PERF_INC(stk_cover_frame_defer);
        CMemberOrder* member_order = agent_manager().member().get_member(ID());
        if (member_order)
            member_order->cover(nullptr);
        return (nullptr);
    }
    cover_scan_frame_timer scan_frame_timer;

    m_best_cover_actual = true;

    const u32 scans_before = m_ce_best->scan_count();
    const CCoverPoint* best_cover = find_best_cover(position_to_cover_from);
    bool scanned = (m_ce_best->scan_count() != scans_before);
    if (!scanned)
    {
        // K7: the inertia of m_ce_best answered (a scan less than its inertia time ago). Taken only for the current
        // cover that still passes the checks against the current threat (or for "no cover" again); otherwise scan.
        const bool keep =
            (best_cover == m_best_cover) && (!m_best_cover || best_cover_still_good(position_to_cover_from));
        if (keep)
            PERF_INC(stk_cover_inertia_kept);
        else
        {
            PERF_INC(stk_cover_inertia_rescan);
            m_ce_best->invalidate();
            best_cover = find_best_cover(position_to_cover_from);
            scanned = (m_ce_best->scan_count() != scans_before);
        }
    }

    if (scanned)
    {
        PERF_INC(stk_cover_scan);
        if (!best_cover)
        {
            PERF_INC(stk_cover_none_found);
            m_cover_none_time = Device.dwTimeGlobal;
            m_cover_none_position = Position();
            m_cover_none_threat = position_to_cover_from;
        }
    }
    if (best_cover)
        m_cover_none_time = 0;

    if (best_cover != m_best_cover)
    {
        on_best_cover_changed(best_cover, m_best_cover);
        m_best_cover = best_cover;
        m_best_cover_advance_cover = 0;
        m_best_cover_can_try_advance = false;
    }

    m_best_cover_value = m_best_cover ? best_cover_value(position_to_cover_from) : flt_max;

    CMemberOrder* member_order = agent_manager().member().get_member(ID());
    if (member_order)
        member_order->cover(m_best_cover);

    return (m_best_cover);
}

void CAI_Stalker::on_restrictions_change()
{
    inherited::on_restrictions_change();
    m_best_cover_actual = false;
    drop_cover_inertia_k7();
#ifdef _DEBUG
    Msg("* [%6d][%s] on_restrictions_change", Device.dwTimeGlobal, cName().c_str());
#endif
}

void CAI_Stalker::on_enemy_change(const CEntityAlive* enemy)
{
    inherited::on_enemy_change(enemy);
    m_item_actuality = false;
    m_best_cover_actual = false;
#ifdef _DEBUG
//	Msg									("* [%6d][%s] on_enemy_change",Device.dwTimeGlobal,*cName());
#endif
}

void CAI_Stalker::on_danger_location_add(const CDangerLocation& location)
{
    if (!m_best_cover)
        return;

    if (m_best_cover->position().distance_to_sqr(location.position()) <= _sqr(location.m_radius))
    {
#ifdef _DEBUG
//		Msg								("* [%6d][%s] on_danger_add",Device.dwTimeGlobal,*cName());
#endif
        m_best_cover_actual = false;
        drop_cover_inertia_k7();
    }
}

void CAI_Stalker::on_danger_location_remove(const CDangerLocation& location)
{
    if (!m_best_cover)
    {
        if (Position().distance_to_sqr(location.position()) <= _sqr(location.m_radius))
        {
#ifdef _DEBUG
//			Msg							("* [%6d][%s] on_danger_remove",Device.dwTimeGlobal,*cName());
#endif
            m_best_cover_actual = false;
            drop_cover_inertia_k7();
        }

        return;
    }

    if (m_best_cover->position().distance_to_sqr(location.position()) <= _sqr(location.m_radius))
    {
#ifdef _DEBUG
//		Msg								("* [%6d][%s] on_danger_remove",Device.dwTimeGlobal,*cName());
#endif
        m_best_cover_actual = false;
        drop_cover_inertia_k7();
    }
}

void CAI_Stalker::on_cover_blocked(const CCoverPoint* cover)
{
#ifdef _DEBUG
//	Msg									("* [%6d][%s] cover is blocked",Device.dwTimeGlobal,*cName());
#endif
    m_best_cover_actual = false;
}

void CAI_Stalker::best_cover_invalidate()
{
    m_best_cover_actual = false;
    m_cover_none_time = 0; // K7: a planner asks for a new search
}

// K7: a danger location or a restriction change may make other covers usable or the current one bad: the next search
// scans and a hold of "no cover" ends
void CAI_Stalker::drop_cover_inertia_k7()
{
    m_cover_none_time = 0;
    if (m_ce_best)
        m_ce_best->invalidate();
}

bool CAI_Stalker::use_smart_covers_only() const
{
    VERIFY(m_ce_best);
    return (m_ce_best->use_smart_covers_only());
}

void CAI_Stalker::use_smart_covers_only(bool value)
{
    VERIFY(m_ce_best);
    m_ce_best->use_smart_covers_only(value);
}
