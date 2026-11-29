////////////////////////////////////////////////////////////////////////////
//	Module 		: patrol_path_params.cpp
//	Created 	: 30.09.2003
//  Modified 	: 29.06.2004
//	Author		: Dmitriy Iassenev
//	Description : Patrol path parameters class
////////////////////////////////////////////////////////////////////////////

#include "pch.hpp"

#include "patrol_path_params.h"
#include "patrol_path_storage.h"
#include "AISpaceBase.hpp"

#include "xrScriptEngine/script_engine.hpp"

namespace
{
// [GW] a runtime patrol path may be removed or replaced by a shorter one (level.patrol_path_remove /
// patrol_paths_load) while the logic still names it: a missing path or point is reported, not dereferenced
const CPatrolPath::CVertex* params_vertex(const CPatrolPathParams& params, u32 index, pcstr what)
{
    if (!params.m_path)
    {
        Msg("! [GW] patrol(\"%s\"):%s(%u): there is no patrol path", params.m_path_name.c_str(), what, index);
        return nullptr;
    }
    const CPatrolPath::CVertex* vertex = params.m_path->vertex(index);
    if (!vertex)
        Msg("! [GW] patrol(\"%s\"):%s(%u): the path has no such point (%u points)", params.m_path_name.c_str(), what,
            index, u32(params.m_path->vertices().size()));
    return vertex;
}
} // namespace

CPatrolPathParams::CPatrolPathParams(LPCSTR caPatrolPathToGo, EPatrolStartType tPatrolPathStart,
    EPatrolRouteType tPatrolPathStop, bool bRandom, u32 index)
    : m_path_name(caPatrolPathToGo)
{
    m_path = GEnv.AISpace->patrol_paths().path(m_path_name, true);

    THROW3(m_path, "There is no patrol path", caPatrolPathToGo);
    if (!m_path)
        Msg("! [GW] patrol(\"%s\"): there is no patrol path - every call of it gives an empty value",
            m_path_name.c_str());

    m_tPatrolPathStart = tPatrolPathStart;
    m_tPatrolPathStop = tPatrolPathStop;
    m_bRandom = bRandom;
    m_previous_index = index;
}

CPatrolPathParams::~CPatrolPathParams() {}
u32 CPatrolPathParams::count() const
{
    VERIFY(m_path);
    if (!m_path)
        return 0;
    return (m_path->vertices().size());
}

const Fvector& CPatrolPathParams::point(u32 index) const
{
    VERIFY(m_path);
    VERIFY(!m_path->vertices().empty());
    if (!m_path || m_path->vertices().empty())
    {
        static const Fvector no_point = {0.f, 0.f, 0.f};
        Msg("! [GW] patrol(\"%s\"):point(%u): there is no patrol path or it has no points", m_path_name.c_str(), index);
        return no_point;
    }
    if (!m_path->vertex(index))
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error,
            "Can't get information about patrol point number %d in the patrol way %s", index, m_path_name.c_str());
        index = (*m_path->vertices().begin()).second->vertex_id();
    }
    VERIFY(m_path->vertex(index));
    return (m_path->vertex(index)->data().position());
}

u32 CPatrolPathParams::level_vertex_id(u32 index) const
{
    const CPatrolPath::CVertex* vertex = params_vertex(*this, index, "level_vertex_id");
    return vertex ? vertex->data().level_vertex_id() : u32(-1);
}

GameGraph::_GRAPH_ID CPatrolPathParams::game_vertex_id(u32 index) const
{
    const CPatrolPath::CVertex* vertex = params_vertex(*this, index, "game_vertex_id");
    return vertex ? vertex->data().game_vertex_id() : GameGraph::_GRAPH_ID(-1);
}

u32 CPatrolPathParams::point(LPCSTR name) const
{
    if (m_path && m_path->point(name))
        return (m_path->point(name)->vertex_id());
    return (u32(-1));
}

u32 CPatrolPathParams::point(const Fvector& point) const
{
    const CPatrolPath::CVertex* vertex = m_path ? m_path->point(point) : nullptr;
    return vertex ? vertex->vertex_id() : u32(-1);
}

bool CPatrolPathParams::flag(u32 index, u8 flag_index) const
{
    const CPatrolPath::CVertex* vertex = params_vertex(*this, index, "flag");
    return vertex && !!(vertex->data().flags() & (u32(1) << flag_index));
}

Flags32 CPatrolPathParams::flags(u32 index) const
{
    if (index == (u32)-1)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "! ERROR: invalid vertex id: [%d] in CPatrolPathParams::flags", index);

    const CPatrolPath::CVertex* vertex = params_vertex(*this, index, "flags");
    return vertex ? Flags32().assign(vertex->data().flags()) : Flags32().assign(0);
}

LPCSTR CPatrolPathParams::name(u32 index) const
{
    const CPatrolPath::CVertex* vertex = params_vertex(*this, index, "name");
    return vertex ? vertex->data().name().c_str() : "";
}

bool CPatrolPathParams::terminal(u32 index) const
{
    const CPatrolPath::CVertex* vertex = params_vertex(*this, index, "terminal");
    return !vertex || vertex->edges().size() == 0;
}
