#pragma once

#include <memory>
#include "npc_cpp_profile.h"

namespace zone_tactics
{
void report_route(CScriptGameObject* npc);

// Both planner objects own the same binding, even if a third-party scheme
// replaces only one half. No script object points back to the planner.
struct Binding
{
    luabind::object slot;
    luabind::functor<bool> dispatch;
    u32 serial;
    bool failed = false;

    Binding(const luabind::object& storage, const luabind::functor<bool>& callback, u32 token)
        : slot(storage), dispatch(callback), serial(token)
    {
    }

    bool call(CScriptGameObject* npc, pcstr phase)
    {
#ifndef LUABIND_NO_EXCEPTIONS
        try
        {
#endif
            return dispatch(npc, slot, phase);
#ifndef LUABIND_NO_EXCEPTIONS
        }
        catch (...)
        {
            failed = true;
            Msg("! [zt_goap] callback failed: %s", phase);
            return false;
        }
#endif
    }

    bool ready(CScriptGameObject* npc)
    {
        if (failed || !npc)
            return false;
        const luabind::object role = slot["role"];
        if (luabind::type(role) != LUA_TTABLE)
            return false;
        const auto expires = luabind::object_cast_nothrow<double>(role["expires"], 0.);
        const auto target = luabind::object_cast_nothrow<u32>(role["target"], u32(-1));
        pcstr reason = !npc->Alive() ? "invalid" : Device.dwTimeGlobal >= expires ? "expired" :
            target >= 65535 || npc->GetBestEnemyId() != target ? "retarget" : nullptr;
        if (!reason)
            return true;
        call(npc, reason);
        return false;
    }
};

class PairEvaluator final : public CScriptPropertyEvaluator
{
public:
    std::shared_ptr<Binding> binding;

    explicit PairEvaluator(const std::shared_ptr<Binding>& owner)
        : CScriptPropertyEvaluator(nullptr, "gw_zone_tactics_ready"), binding(owner) {}

    _value_type evaluate() override
    {
        return binding->ready(m_object) && binding->call(m_object, "evaluate");
    }
};

class PairAction final : public CScriptActionBase
{
    u32 order = 0, progress = 0, lastSample = 0, samples = 0;
    float best = 0.f;
    Fvector progressPosition{};
    bool sent = false, retried = false;

public:
    std::shared_ptr<Binding> binding;

    PairAction(const std::shared_ptr<Binding>& owner, const CScriptActionBase& prototype)
        : CScriptActionBase(nullptr, "gw_zone_tactics_pair"), binding(owner)
    {
        for (const auto& c : prototype.conditions().conditions())
            add_condition(c);
        for (const auto& c : prototype.effects().conditions())
            add_effect(c);
    }

    void initialize() override
    {
        CScriptActionBase::initialize();
        order = 0;
        if (!binding->ready(m_object))
            return;
        m_object->set_desired_position();
        m_object->set_desired_direction();
        binding->call(m_object, "initialize");
    }

    void execute() override
    {
        CScriptActionBase::execute();
        if (binding->ready(m_object))
            binding->call(m_object, "execute");
        else
            binding->call(m_object, "cease");
    }

    void finalize() override
    {
        binding->call(m_object, "finalize");
        CScriptActionBase::finalize();
    }

    // The caller has checked ownership, graph restrictions and squad spacing.
    int advance(u32 token, u32 vertex, bool smart, u32 timeout)
    {
        const auto reject = [&](pcstr reason)
        {
            if (npc_combat_stats::enabled())
                Msg("* [zt_route] npc=%u vertex=%u reason=%s", m_object ? unsigned(m_object->ID()) : 65535u, vertex, reason);
            return -1;
        };
        if (!token || !timeout || timeout > 10000)
            return reject("parameters");
        if (!m_object || !m_object->Alive())
            return reject("owner");
        if (!ai().get_level_graph() || !ai().level_graph().valid_vertex_id(vertex))
            return reject("graph");
        const luabind::object role = binding->slot["role"];
        if (luabind::type(role) != LUA_TTABLE)
            return reject("role");
        if (luabind::object_cast_nothrow<u32>(role["reservation"], 0u) != token)
            return reject("reservation");
        if (luabind::object_cast_nothrow<u32>(role["vid"], u32(-1)) != vertex)
            return reject("destination");
        if (!m_object->accessible_vertex_id(vertex))
            return reject("restriction");
        if (luabind::object_cast_nothrow<u32>(binding->slot["sent"], u32(-1)) != vertex)
            sent = false;
        const auto now = Device.dwTimeGlobal;
        const float distance = m_object->Position().distance_to_sqr(ai().level_graph().vertex_position(vertex));
        if (m_object->level_vertex_id() == vertex || (!smart && distance < 0.8f))
        {
            if (retried && order == token && npc_combat_stats::enabled())
                Msg("* [zt_route] npc=%u vertex=%u reason=arrived_after_replan", unsigned(m_object->ID()), vertex);
            return 0;
        }
        // Lua clears sent while waiting for a cover. Resume with a fresh progress window.
        if (order != token || !sent)
        {
            if (order != token)
                retried = false;
            order = token;
            sent = false;
            progressPosition = m_object->Position();
            samples = 0;
            progress = now;
            best = distance;
        }
        // Distances are squared. Require ten centimetres of net approach at any range.
        if (distance < best && sqrtf(best) - sqrtf(distance) >= .1f)
        {
            best = distance;
            progressPosition = m_object->Position();
            progress = now;
        }
        const u32 gap = samples ? now - lastSample : 0;
        lastSample = now;
        ++samples;
        const float shift2 = progressPosition.distance_to_sqr(m_object->Position());
        if (now - progress > timeout)
        {
            if (npc_combat_stats::enabled())
                report_route(m_object);
            if (npc_combat_stats::enabled())
                Msg("* [zt_route] npc=%u vertex=%u reason=timeout here=%u age=%u gap=%u samples=%u d2=%.3f best2=%.3f "
                    "move=%d desired=%d done=%d retry=%d smart=%d shift2=%.3f",
                    unsigned(m_object->ID()), vertex, m_object->level_vertex_id(), now - progress, gap, samples,
                    distance, best, int(m_object->movement_type()), int(m_object->target_movement_type()),
                    int(m_object->path_completed()), int(retried), int(smart), shift2);
            return -1;
        }
        // A running animation can be pinned by another NPC. Do not interrupt
        // a real lateral detour or infer a stall from a single missed update.
        if (sent && !retried && samples >= 2 && now - progress >= timeout / 2 && shift2 < .04f &&
            luabind::object_cast_nothrow<bool>(binding->slot["retry_move"], false))
        {
            // Setting the same vertex alone preserves the old path's actuality.
            if (npc_combat_stats::enabled())
                report_route(m_object);
            m_object->inactualize_level_path();
            sent = false;
            retried = true;
            if (npc_combat_stats::enabled())
                Msg("* [zt_route] npc=%u vertex=%u reason=replan age=%u shift2=%.3f move=%d",
                    unsigned(m_object->ID()), vertex, now - progress, shift2, int(m_object->movement_type()));
        }
        if (sent && m_object->path_type() == MovementManager::ePathTypeLevelPath)
            return 1;
        m_object->set_path_type(MovementManager::ePathTypeLevelPath);
        m_object->set_dest_level_vertex_id(vertex);
        sent = true;
        return 2;
    }
};
} // namespace zone_tactics
