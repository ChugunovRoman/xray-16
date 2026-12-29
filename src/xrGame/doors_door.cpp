////////////////////////////////////////////////////////////////////////////
//	Created		: 24.06.2009
//	Author		: Dmitriy Iassenev
//	Copyright (C) GSC Game World - 2009
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "addon_object_events.h"
#include "doors_door.h"
#include "PhysicObject.h"
#include "ai_obstacle.h"
#include "Include/xrRender/Kinematics.h"
#include "xrPhysics/PhysicsShell.h"
#include "xrScriptEngine/script_callback_ex.h"
#include "script_game_object.h"
// CScriptGameObject::object() is an inline defined in script_game_object_impl.h: without it a CMake unity batch
// (Linux, macOS) that holds no other includer of that header fails to link
#include "script_game_object_impl.h"
#include "doors.h"
#include "doors_actor.h"

using doors::door;
using doors::actor;
using doors::door_state;

// During net_Stop / level unload, doors may outlive stalker_movement_manager_obstacles::m_doors_actor;
// m_initiators can then hold dangling actor*. Calling on_door_destroy would run std::find on freed memory.
static void notify_actor_door_destroyed(actor* const a, door& d)
{
    if (!a)
        return;
#if defined(XR_PLATFORM_WINDOWS) && defined(_MSC_VER)
    __try
    {
        a->on_door_destroy(d);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
#else
    a->on_door_destroy(d);
#endif
}

[[maybe_unused]] static bool valid(door_state const state)
{
    return (state == doors::door_state_open) || (state == doors::door_state_closed);
}

door::door(CPhysicObject* object)
    : m_object(*object), m_state(door_state_open), m_previous_state(door_state_open), m_target_state(door_state_open),
      m_registered_position(object->Position()), m_locked(false)
{
    if (object->Visual())
        object->Center(m_registered_position);

    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (!m_object.get_door_vectors(m_closed_vector, m_open_vector))
    {
        m_closed_vector.set(1.f, 0.f, 0.f);
        m_open_vector.set(0.f, 0.f, 1.f);
    }

    Fmatrix invert;
    invert.invert(m_object.XFORM());
    invert.transform_dir(m_open_vector);
    invert.transform_dir(m_closed_vector);

    float const length = 1.1f;
    m_open_vector.mul(length);
    m_closed_vector.mul(length);

    m_object.set_ai_obstacle(false);
    m_object.spatial.type |= STYPE_VISIBLEFORAI;
}

door::~door()
{
    m_object.spatial.type &= ~STYPE_VISIBLEFORAI;

    if (m_initiators.empty())
        return;

    actors_type initiators;
    initiators.swap(m_initiators);
    for (actor* const a : initiators)
        notify_actor_door_destroyed(a, *this);
}

Fvector const& door::position() const
{
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    return m_registered_position;
}

Fmatrix const& door::get_matrix() const
{
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    return m_object.XFORM();
}

Fvector const& door::get_vector(door_state const state) const
{
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (state == door_state_open)
        return m_open_vector;
    else
        return m_closed_vector;
}

// Use the moving physics box, including its hinge offset. Script notifications describe only
// the two end positions and can lag behind a lock applied during a swing.
bool door::locked_leaf(Fmatrix& matrix, Fvector& span) const
{
    if (!m_locked)
        return false;

    auto* shell = m_object.PPhysicsShell();
    auto* visual = m_object.Visual() ? m_object.Visual()->dcast_PKinematics() : nullptr;
    if (visual && shell && shell->isFullActive())
    {
        const u16 id = visual->LL_BoneID("door");
        if (auto* element = id != BI_NONE ? shell->get_Element(id) : nullptr)
        {
            const auto& shape = visual->LL_GetData(id).shape;
            if (shape.type == SBoneShape::stBox)
            {
                const Fobb& box = shape.box;
                element->GetGlobalTransformDynamic(&matrix);
                span.mul(box.m_rotate.i, 2.f * box.m_halfsize.x);
                Fvector origin;
                matrix.transform_tiny(origin, Fvector().mad(box.m_translate, span, -.5f));
                matrix.c = origin;
                return true;
            }
        }
    }

    matrix = get_matrix();
    span = get_vector(m_state);
    return true;
}

bool door::is_locked(door_state const state) const
{
    VERIFY(valid(state));
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (m_state != state)
        return m_locked;

    return false;
}

bool door::is_blocked(door_state const state) const
{
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (m_initiators.empty())
        return false;

    return (m_target_state != state);
}

#ifdef DEBUG
extern BOOL g_debug_doors;
#endif // #ifdef DEBUG

void door::lock()
{
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (m_locked)
        return;
    m_locked = true;
    m_object.set_ai_obstacle(true);
    if (m_object.is_spawned())
        m_object.obstacle().on_move();
#ifdef DEBUG
    if (g_debug_doors)
        Msg("door[%s] is locked", m_object.cName().c_str());
#endif // #ifdef DEBUG
}

void door::unlock()
{
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (!m_locked)
        return;
    m_locked = false;
    m_object.set_ai_obstacle(false);
#ifdef DEBUG
    if (g_debug_doors)
        Msg("door[%s] is unlocked", m_object.cName().c_str());
#endif // #ifdef DEBUG
}

//Alundaio: Modified to pass the initiator to ph_door:use_callback
void door::change_state(actor* initiator)
{
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (m_state == m_target_state)
        return;
    if (m_object.getDestroy())
    {
        m_target_state = door_state::door_state_open;
        return;
    }


    if (!m_object.is_spawned())
        return;

    m_object.callback(GameObject::eUseObject)(m_object.lua_game_object(), initiator ? static_cast<CScriptGameObject*>(initiator->lua_game_object()) : nullptr);
    {
        CScriptGameObject* const who = initiator ? initiator->lua_game_object() : nullptr;
        gw::addons::objevents::ObjectUse(&m_object, who ? &who->object() : nullptr);
    }
#ifdef DEBUG
    if (g_debug_doors)
        Msg("door[%s] started to change its state to [%s]", m_object.cName().c_str(),
            m_target_state == door_state_open ? "open" : "closed");
#endif // #ifdef DEBUG
}
//Alundaio: END

void door::change_state(actor* const initiator, door_state const start_state, door_state const stop_state)
{
    VERIFY(valid(start_state));
    VERIFY(valid(stop_state));

    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    if (start_state == door_state_closed)
    {
        actors_type::iterator const found = std::find(m_initiators.begin(), m_initiators.end(), initiator);
        if (found != m_initiators.end())
        {
#ifdef DEBUG
            if (g_debug_doors)
                Msg("door[%s] removed initiator[%s] to keep door %s", m_object.cName().c_str(), initiator->get_name(),
                    m_target_state == door_state_open ? "open" : "closed");
#endif // #ifdef DEBUG
            m_initiators.erase(found);
        }

        if (m_initiators.empty())
            m_target_state = m_state;
        return;
    }

    if (m_initiators.empty())
    {
        m_initiators.push_back(initiator);
        m_target_state = start_state;
#ifdef DEBUG
        if (g_debug_doors)
            Msg("door[%s] added initiator[%s] to keep door %s", m_object.cName().c_str(), initiator->get_name(),
                m_target_state == door_state_open ? "open" : "closed");
#endif // #ifdef DEBUG
        if (start_state == door_state_open && m_state != door_state_open)
            change_state(initiator); //Alundaio: Pass the initiator! We need to know who is trying to open door!
        return;
    }

    if (m_target_state == start_state)
    {
#ifdef DEBUG
        if (g_debug_doors)
            Msg("door[%s] added initiator[%s] to keep door %s", m_object.cName().c_str(), initiator->get_name(),
                m_target_state == door_state_open ? "open" : "closed");
#endif // #ifdef DEBUG
        if (std::find(m_initiators.begin(), m_initiators.end(), initiator) == m_initiators.end())
            m_initiators.push_back(initiator);
        return;
    }

    actors_type::iterator const found = std::find(m_initiators.begin(), m_initiators.end(), initiator);
    if (found != m_initiators.end())
    {
#ifdef DEBUG
        if (g_debug_doors)
            Msg("door[%s] removed initiator[%s] to keep door %s", m_object.cName().c_str(), initiator->get_name(),
                m_target_state == door_state_open ? "open" : "closed");
#endif // #ifdef DEBUG
        m_initiators.erase(found);
    }

    if (!m_initiators.empty())
        return;

    m_target_state = m_state;
}

void door::change_state(actor* const initiator, doors::door_state const state)
{
    VERIFY(valid(state));
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    change_state(initiator, state, state == door_state_open ? door_state_closed : door_state_open);
}

void door::on_change_state(door_state const state)
{
    VERIFY(valid(state));
    VERIFY(valid(m_state));
    VERIFY(valid(m_target_state));
    VERIFY(valid(m_previous_state));

    //	this could happen when doors hasn't been open but is used to be closed already or vice versa
    //	VERIFY						( m_state == door_state_open );
    m_state = state;
    // The leaf can rotate without the root XFORM changing.
    if (m_locked && m_object.is_spawned())
        m_object.obstacle().on_move();

    if (m_initiators.empty())
        m_previous_state = state;
}

#ifdef DEBUG
LPCSTR door::get_name() const { return m_object.cName().c_str(); }
shared_str door::get_initiators_ids() const
{
    u32 buffer_size = 1;
    actors_type::const_iterator i = m_initiators.begin();
    actors_type::const_iterator const e = m_initiators.end();
    for (; i != e; ++i)
        buffer_size += xr_strlen((*i)->get_name()) + 2;

    pstr const result = (pstr)xr_alloca(buffer_size);
    *result = 0;
    pstr j = result;
    u32 left_size = buffer_size;
    for (i = m_initiators.begin(); i != e; ++i)
    {
        u32 const length = xr_strlen((*i)->get_name());
        memcpy(j, (*i)->get_name(), length);
        j += length;
        *j++ = ',';
        *j++ = ' ';
        left_size = buffer_size - (j - result);
    }

    if (buffer_size > 1)
        result[buffer_size - 2] = 0;

    return result;
}

bool door::check_initiator(actor const* const initiator) const
{
    return std::find(m_initiators.begin(), m_initiators.end(), initiator) != m_initiators.end();
}
#endif // #ifdef DEBUG
