#include "StdAfx.h"
#include "map_location.h"
#include "map_spot.h"
#include "map_manager.h"
#include "map_spot_cvars.h"

#include "Level.h"
#include "xrEngine/xr_object.h"
#include "ai_space.h"
#include "xrAICore/Navigation/game_graph.h"
#include "xrServer.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "ui/UIXmlInit.h"
#include "ui/UIMap.h"
#include "alife_simulator.h"
#include "xrAICore/Navigation/graph_engine.h"
#include "Actor.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "alife_object_registry.h"
#include "relation_registry.h"
#include "InventoryOwner.h"
#include "Common/object_broker.h"
#include "level_changer.h"
#include "actor_memory.h"
#include "visual_memory_manager.h"
#include "xrScriptEngine/script_engine.hpp"
#include "xrEngine/EngineThreading.h"
#include "location_manager.h"
#include "GameTask.h"
#include "GametaskManager.h"
#include "ActorHelmet.h"
#include "Inventory.h"
#include "MutantEvolution.h"
#include "entity_alive.h"

CMapLocation::CMapLocation(pcstr type, u16 object_id)
    : m_objectID(object_id),
      m_owner_se_object(ai().get_alife() ? ai().alife().objects().object(m_objectID, true) : nullptr)
{
    m_flags.zero();
    m_flags.set(eHintEnabled, true);

    LoadSpot(type);
    DisablePointer();
    EnableSpot();

    if (!IsGameTypeSingle())
        m_cached.m_LevelName = Level().name();
}

void CMapLocation::destroy()
{
    delete_data(m_level_spot);
    delete_data(m_level_spot_pointer);
    delete_data(m_minimap_spot);
    delete_data(m_minimap_spot_pointer);
    delete_data(m_complex_spot);
    delete_data(m_complex_spot_pointer);

    delete_data(m_level_map_spot_border);
    delete_data(m_mini_map_spot_border);
    delete_data(m_complex_spot_border);

    delete_data(m_level_map_spot_border_na);
    delete_data(m_mini_map_spot_border_na);
    delete_data(m_complex_spot_border_na);
}

void CMapLocation::LoadSpot(pcstr type, bool reload)
{
    auto& uiXml = CMapManager::m_uiSpotXml;

    string512 path_base, path;
    xr_strcpy(path_base, type);
    R_ASSERT3(uiXml.NavigateToNode(path_base, 0), "XML node not found in file map_spots.xml", path_base);
    if (!reload)
    {
        pcstr s = uiXml.ReadAttrib(path_base, 0, "hint", "no hint");
        SetHint(s);

        s = uiXml.ReadAttrib(path_base, 0, "store", nullptr);
        if (s)
            m_flags.set(eSerailizable, true);

        s = uiXml.ReadAttrib(path_base, 0, "no_offline", nullptr);
        if (s)
            m_flags.set(eHideInOffline, true);

        m_ttl = uiXml.ReadAttribInt(path_base, 0, "ttl", 0);
        if (m_ttl > 0)
        {
            m_flags.set(eTTL, true);
            UpdateTTL();
        }

        s = uiXml.ReadAttrib(path_base, 0, "pos_to_actor", nullptr);
        if (s)
            m_flags.set(ePosToActor, true);
    }

    strconcat(path, path_base, ":level_map");
    XML_NODE node = uiXml.NavigateToNode(path, 0);
    if (node)
    {
        pcstr str = uiXml.ReadAttrib(path, 0, "spot", "");
        if (xr_strlen(str))
        {
            if (!m_level_spot)
                m_level_spot = xr_new<CMapSpot>(this);
            m_level_spot->Load(uiXml, str);
        }
        else
            xr_delete(m_level_spot);

        m_spot_border_names[0] = uiXml.ReadAttrib(path, 0, "spot_a", "level_map_spot_border");
        m_spot_border_names[1] = uiXml.ReadAttrib(path, 0, "spot_na", "");

        str = uiXml.ReadAttrib(path, 0, "pointer", "");
        if (xr_strlen(str))
        {
            if (!m_level_spot_pointer)
                m_level_spot_pointer = xr_new<CMapSpotPointer>(this);
            m_level_spot_pointer->Load(uiXml, str);
        }
        else
            xr_delete(m_level_spot_pointer);
    }
    else
    {
        xr_delete(m_level_spot);
        xr_delete(m_level_spot_pointer);
    }

    strconcat(path, path_base, ":mini_map");
    node = uiXml.NavigateToNode(path, 0);
    if (node)
    {
        pcstr str = uiXml.ReadAttrib(path, 0, "spot", "");
        if (xr_strlen(str))
        {
            if (!m_minimap_spot)
                m_minimap_spot = xr_new<CMiniMapSpot>(this);
            m_minimap_spot->Load(uiXml, str);
        }
        else
            xr_delete(m_minimap_spot);
        m_spot_border_names[2] = uiXml.ReadAttrib(path, 0, "spot_a", "mini_map_spot_border");
        m_spot_border_names[3] = uiXml.ReadAttrib(path, 0, "spot_na", "");

        str = uiXml.ReadAttrib(path, 0, "pointer", "");
        if (xr_strlen(str))
        {
            if (!m_minimap_spot_pointer)
                m_minimap_spot_pointer = xr_new<CMapSpotPointer>(this);
            m_minimap_spot_pointer->Load(uiXml, str);
        }
        else
            xr_delete(m_minimap_spot_pointer);
    }
    else
    {
        xr_delete(m_minimap_spot);
        xr_delete(m_minimap_spot_pointer);
    }

    strconcat(path, path_base, ":complex_spot");
    node = uiXml.NavigateToNode(path, 0);
    if (node)
    {
        pcstr str = uiXml.ReadAttrib(path, 0, "spot", "");
        if (xr_strlen(str))
        {
            if (!m_complex_spot)
                m_complex_spot = xr_new<CComplexMapSpot>(this);
            m_complex_spot->Load(uiXml, str);
        }
        else
            xr_delete(m_complex_spot);
        m_spot_border_names[4] = uiXml.ReadAttrib(path, 0, "spot_a", "complex_map_spot_border");
        m_spot_border_names[5] = uiXml.ReadAttrib(path, 0, "spot_na", "");

        str = uiXml.ReadAttrib(path, 0, "pointer", "");
        if (xr_strlen(str))
        {
            if (!m_complex_spot_pointer)
                m_complex_spot_pointer = xr_new<CMapSpotPointer>(this);
            m_complex_spot_pointer->Load(uiXml, str);
        }
        else
            xr_delete(m_complex_spot_pointer);
    }
    else
    {
        xr_delete(m_complex_spot);
        xr_delete(m_complex_spot_pointer);
    }

    if (m_minimap_spot == nullptr && m_level_spot == nullptr && m_complex_spot == nullptr)
        DisableSpot();
}

void CMapLocation::InitUserSpot(const shared_str& level_name, const Fvector& pos)
{
    m_cached.m_LevelName = level_name;
    m_position_global = pos;
    m_position_on_map.set(pos.x, pos.z);
    m_cached.m_graphID = GameGraph::_GRAPH_ID(-1);
    m_cached.m_Position.set(pos.x, pos.z);
    m_cached.m_Direction.set(0.f, 0.f);

    if (ai().get_alife())
    {
        const CGameGraph::SLevel& level = ai().game_graph().header().level(level_name.c_str());
        float min_dist = 128; // flt_max;

        GameGraph::_GRAPH_ID n = ai().game_graph().header().vertex_count();

        for (GameGraph::_GRAPH_ID i = 0; i < n; ++i)
        {
            if (ai().game_graph().vertex(i)->level_id() == level.id())
            {
                float distance = ai().game_graph().vertex(i)->game_point().distance_to_sqr(m_position_global);
                if (distance < min_dist)
                {
                    min_dist = distance;
                    m_cached.m_graphID = i;
                }
            }
        }
        if (!ai().game_graph().vertex(m_cached.m_graphID))
        {
            Msg("qweasdd! Cannot assign game vertex for CUserDefinedMapLocation [map=%s]", level_name.c_str());
            R_ASSERT(ai().game_graph().vertex(m_cached.m_graphID));
        }
    }
}

void CMapLocation::CalcPosition()
{
    // The smoothing step is the time since the previous call: a second call in the same frame does not step again,
    // and a location not computed for a while (another level, PDA closed) catches up at once (t is clamped to 1)
    const u32 elapsed_ms = Device.dwTimeGlobal - m_position_time;
    m_position_time = Device.dwTimeGlobal;
    m_position_frame = Device.dwFrame;

    if (m_flags.test(ePosToActor) && Level().CurrentEntity())
    {
        m_position_global = Level().CurrentEntity()->Position();
        m_cached.m_Position.set(m_position_global.x, m_position_global.z);
        m_display_position = m_cached.m_Position;
        m_display_position_valid = true;
        return;
    }

    IGameObject* pObject = Level().Objects.net_Find(m_objectID);
    if (!pObject)
    {
        if (m_owner_se_object)
        {
            if (m_owner_se_object->m_bOnline)
            {
                // Online: no smoothing. A squad has no client object even online and its server position is
                // copied from the commander only on the ALife squad update, so it lags and moves in steps;
                // follow the commander's client object instead (the real NPC position every frame)
                IGameObject* commander = nullptr;
                const auto* squad = smart_cast<const CSE_ALifeOnlineOfflineGroup*>(m_owner_se_object);
                if (squad && !squad->squad_members().empty())
                    commander = Level().Objects.net_Find(squad->squad_members().begin()->first);

                m_position_global = commander ? commander->Position() : m_owner_se_object->draw_level_position();
                m_cached.m_Position.set(m_position_global.x, m_position_global.z);
                m_display_position = m_cached.m_Position;
                m_display_position_valid = true;
                return;
            }

            m_position_global = m_owner_se_object->draw_level_position();
            m_cached.m_Position.set(m_position_global.x, m_position_global.z);
            if (!g_map_spot_config.test(MAP_SPOT_SMOOTH))
            {
                m_display_position = m_cached.m_Position;
                m_display_position_valid = true;
            }
            else
            {
                if (!m_display_position_valid || m_display_position.x > 9999.f)
                {
                    m_display_position = m_cached.m_Position;
                    m_display_position_valid = true;
                }
                else
                {
                    float t = (elapsed_ms / 1000.f) * ps_map_spot_smooth_speed;
                    if (t > 1.f)
                        t = 1.f;
                    m_display_position.x += (m_cached.m_Position.x - m_display_position.x) * t;
                    m_display_position.y += (m_cached.m_Position.y - m_display_position.y) * t;
                }
            }
        }
    }
    else
    {
        m_position_global = pObject->Position();
        m_cached.m_Position.set(m_position_global.x, m_position_global.z);
        m_display_position = m_cached.m_Position;
        m_display_position_valid = true;
    }
}

void CMapLocation::RefreshPosition()
{
    if (m_position_frame != Device.dwFrame)
        CalcPosition();
}

const Fvector2& CMapLocation::GetDisplayPosition() const
{
    return m_display_position_valid ? m_display_position : m_cached.m_Position;
}

const Fvector2& CMapLocation::CalcDirection()
{
    if (Level().CurrentViewEntity() && Level().CurrentViewEntity()->ID() == m_objectID)
    {
        m_cached.m_Direction.set(Device.vCameraDirection.x, Device.vCameraDirection.z);
    }
    else
    {
        IGameObject* pObject = Level().Objects.net_Find(m_objectID);
        if (!pObject)
            m_cached.m_Direction.set(0.0f, 0.0f);
        else
        {
            const Fvector& op = pObject->Direction();
            m_cached.m_Direction.set(op.x, op.z);
        }
    }

    if (m_flags.test(ePosToActor))
    {
        IGameObject* pObject = Level().Objects.net_Find(m_objectID);
        if (pObject)
        {
            Fvector2 dcp, obj_pos;
            dcp.set(Device.vCameraPosition.x, Device.vCameraPosition.z);
            obj_pos.set(pObject->Position().x, pObject->Position().z);
            m_cached.m_Direction.sub(obj_pos, dcp);
            m_cached.m_Direction.normalize_safe();
        }
    }
    return m_cached.m_Direction;
}

void CMapLocation::CalcLevelName()
{
    if (m_owner_se_object && ai().get_game_graph())
    {
        if (m_cached.m_graphID != m_owner_se_object->m_tGraphID)
        {
            m_cached.m_LevelName = ai().game_graph()
                                       .header()
                                       .level(ai().game_graph().vertex(m_owner_se_object->m_tGraphID)->level_id())
                                       .name();
            m_cached.m_graphID = m_owner_se_object->m_tGraphID;
        }
    }
    else
    {
        m_cached.m_LevelName = Level().name();
    }
}

bool CMapLocation::Update(const shared_str& current_level) // returns actual
{
    R_ASSERT1_CURE(m_cached.m_updatedFrame != Device.dwFrame, return m_cached.m_Actuality);

    if (m_flags.test(eTTL))
    {
        if (m_actual_time < Device.dwTimeGlobal)
        {
            m_cached.m_Actuality = false;
            m_cached.m_updatedFrame = Device.dwFrame;
            return m_cached.m_Actuality;
        }
    }

    IGameObject* pObject = Level().Objects.net_Find(m_objectID);

    if (m_owner_se_object || (!IsGameTypeSingle() && pObject))
    {
        m_cached.m_Actuality = true;
        if (IsGameTypeSingle())
            CalcLevelName();

        // Locations of other levels are shown only by the PDA maps: CMapLocation::UpdateSpot computes their
        // position on demand (RefreshPosition), so the frames with the PDA closed do not pay for them
        if (m_flags.test(ePosToActor) || m_cached.m_LevelName == current_level)
            CalcPosition();
    }
    else
        m_cached.m_Actuality = false;

    m_cached.m_updatedFrame = Device.dwFrame;
    return m_cached.m_Actuality;
}

// map_update_lod (26-framemove-game-next.md, CMapManager::Update): a location is hot - updated every frame - if it was
// never updated or not for a whole interval, has a TTL or follows the actor, or lies on the current level within
// hot_dist of the camera (the minimap shows ~50 m around it: the relation icon and the "enemy seen now" of the spots
// the player can see stay exact)
bool CMapLocation::UpdateLodSkippable(u32 interval, const Fvector& camera, const shared_str& current_level) const
{
    constexpr float hot_dist = 100.f;
    if (m_cached.m_updatedFrame == u32(-1) || Device.dwFrame - m_cached.m_updatedFrame >= interval)
        return false;
    if (m_flags.test(eTTL) || m_flags.test(ePosToActor))
        return false;
    if (m_cached.m_LevelName == current_level && m_position_global.distance_to_xz_sqr(camera) < hot_dist * hot_dist)
        return false;
    return true;
}

// The minimap cull (26-framemove-game-next.md, CUIMiniMap::UpdateSpots): UpdateSpot of a minimap spot that is not
// visible only places it (SetWndPos, task border state, position on demand) - unless it has a pointer or a border
// (drawn at the rim / attached whatever the distance), belongs to the actor, lies on another level (the pointer path)
// or has no position yet. The last position (this frame's or at most map_update_lod frames old) is enough to tell
// "far beyond the map" with the margin the caller puts into dist_sqr
bool CMapLocation::MiniMapFarAway(const shared_str& map_name, const Fvector2& center, float dist_sqr) const
{
    if (!m_minimap_spot || m_flags.test(ePosToActor) || PointerEnabled() || m_spot_border_names[3].size() ||
        m_position_frame == u32(-1) || m_cached.m_LevelName != map_name)
        return false;
    const Fvector2& position = GetDisplayPosition();
    const float dx = position.x - center.x;
    const float dy = position.y - center.y;
    return dx * dx + dy * dy > dist_sqr;
}

void CMapLocation::UpdateTTL()
{
    if (!m_flags.test(eTTL))
        return;
    m_actual_time = Device.dwTimeGlobal + m_ttl * 1000;
}

extern xr_vector<CLevelChanger*> g_lchangers;
xr_vector<u32> map_point_path;

namespace
{
void EnsureAttachedToMap(CUICustomMap* map, CUIWindow* child)
{
    if (!map || !child)
        return;

    CUIWindow* parent = child->GetParent();
    if (parent == map)
        return;

    if (parent)
        parent->DetachChild(child);

    map->AttachChild(child);
}
} // namespace

void CMapLocation::UpdateSpot(CUICustomMap* map, CMapSpot* sp)
{
    if (map->MapName() == GetLevelName())
    {
        bool b_alife = !!ai().get_alife();

        if (b_alife && m_flags.test(eHideInOffline) && !m_owner_se_object->m_bOnline)
        {
            return;
        }

        if (b_alife && m_owner_se_object->m_flags.test(CSE_ALifeObject::flVisibleForMap) == FALSE)
        {
            return;
        }

        if (IsGameTypeSingle())
        {
            CGameTask* ml_task = Level().GameTaskManager().HasGameTask(this, true);
            if (ml_task)
            {
                CGameTask* storyTask = Level().GameTaskManager().ActiveTask(eTaskTypeStoryline);
                CGameTask* additionalTask = Level().GameTaskManager().ActiveTask(eTaskTypeAdditional);
                const bool border_show = ml_task == storyTask || ml_task == additionalTask;
                if (m_minimap_spot)
                {
                    m_minimap_spot->show_static_border(border_show);
                }
                if (m_level_spot)
                {
                    m_level_spot->show_static_border(border_show);
                }
                if (m_complex_spot)
                {
                    m_complex_spot->show_static_border(border_show);
                }
            }
        }

        // update spot position (smoothed for offline objects only; online squads follow the commander's client
        // object); not computed yet this frame for another level
        RefreshPosition();
        Fvector2 position = GetDisplayPosition();

        m_position_on_map =
            map->ConvertRealToLocal(position, (map->Heading()) ? false : true); // for visibility calculating

        sp->SetWndPos(m_position_on_map);

        const Frect& wnd_rect = sp->GetWndRect();

        if (map->IsRectVisible(wnd_rect))
        {
            // update heading if needed
            if (sp->Heading() && !sp->GetConstHeading())
            {
                Fvector2 dir_global = CalcDirection();
                float h = dir_global.getH();
                float h_ = map->GetHeading() + h;
                sp->SetHeading(h_);
            }
            EnsureAttachedToMap(map, sp);
        }

        if (IsGameTypeSingle())
        {
            CMapSpot* s = GetSpotBorder(sp);
            if (s)
            {
                s->SetWndPos(sp->GetWndPos());
                EnsureAttachedToMap(map, s);
            }
        }

        bool b_pointer = (GetSpotPointer(sp) && map->NeedShowPointer(wnd_rect));

        if (map->Heading())
        {
            m_position_on_map = map->ConvertRealToLocal(position, true); // for drawing
            sp->SetWndPos(m_position_on_map);
        }

        if (b_pointer)
            UpdateSpotPointer(map, GetSpotPointer(sp));
    }
    else if (Level().name() == map->MapName() && GetSpotPointer(sp))
    {
        GameGraph::_GRAPH_ID dest_graph_id;

        dest_graph_id = m_owner_se_object->m_tGraphID;

        map_point_path.clear();

        VERIFY(Actor());
        GraphEngineSpace::CGameVertexParams params(Actor()->locations().vertex_types(), flt_max);
        bool res = ai().graph_engine().search(
            ai().game_graph(), Actor()->ai_location().game_vertex_id(), dest_graph_id, &map_point_path, params);

        if (res)
        {
            // XXX: wtf?
            //xr_vector<u32>::reverse_iterator it = map_point_path.rbegin();
            //xr_vector<u32>::reverse_iterator it_e = map_point_path.rend();

            xr_vector<CLevelChanger*>::iterator lit = g_lchangers.begin();
            // xr_vector<CLevelChanger*>::iterator lit_e = g_lchangers.end();
            bool bDone = false;
            // for(; (it!=it_e)&&(!bDone) ;++it){
            //	for(lit=g_lchangers.begin();lit!=lit_e; ++lit){

            //		if((*it)==(*lit)->ai_location().game_vertex_id() )
            //		{
            //			bDone = true;
            //			break;
            //		}

            //	}
            //}
            static bool bbb = false;
            if (!bDone && bbb)
            {
                Msg("! Error. Path from actor to selected map spot does not contain level changer :(");
                Msg("Path:");
                xr_vector<u32>::iterator it = map_point_path.begin();
                xr_vector<u32>::iterator it_e = map_point_path.end();
                for (; it != it_e; ++it)
                {
                    //					Msg("%d-%s",(*it),ai().game_graph().vertex(*it));
                    Msg("[%d] level[%s]", (*it),
                        ai().game_graph().header().level(ai().game_graph().vertex(*it)->level_id()).name().c_str());
                }
                Msg("- Available LevelChangers:");
                xr_vector<CLevelChanger *>::iterator lit, lit_e;
                lit_e = g_lchangers.end();
                for (lit = g_lchangers.begin(); lit != lit_e; ++lit)
                {
                    GameGraph::_GRAPH_ID gid = (*lit)->ai_location().game_vertex_id();
                    Msg("[%d]", gid);
                    Fvector p = ai().game_graph().vertex(gid)->level_point();
                    Msg("lch_name=%s pos=%f %f %f",
                        ai().game_graph().header().level(ai().game_graph().vertex(gid)->level_id()).name().c_str(), p.x, p.y,
                        p.z);
                }
            };
            if (bDone)
            {
                Fvector2 position;
                position.set((*lit)->Position().x, (*lit)->Position().z);
                m_position_on_map = map->ConvertRealToLocal(position, false);
                UpdateSpotPointer(map, GetSpotPointer(sp));
            }
            else
            {
                xr_vector<u32>::reverse_iterator it = map_point_path.rbegin();
                xr_vector<u32>::reverse_iterator it_e = map_point_path.rend();
                for (; (it != it_e) && (!bDone); ++it)
                {
                    if (ai().game_graph().header().level(ai().game_graph().vertex(*it)->level_id()).name().c_str() ==
                        Level().name())
                        break;
                }
                if (it != it_e)
                {
                    Fvector p = ai().game_graph().vertex(*it)->level_point();
                    if (Actor()->Position().distance_to_sqr(p) > 45.0f * 45.0f)
                    {
                        Fvector2 position;
                        position.set(p.x, p.z);
                        m_position_on_map = map->ConvertRealToLocal(position, false);
                        UpdateSpotPointer(map, GetSpotPointer(sp));
                    }
                }
            }
        }
    }
}

void CMapLocation::UpdateSpotPointer(CUICustomMap* map, CMapSpotPointer* sp)
{
    if (sp->GetParent() == map)
        return; // already is child
    float heading;
    Fvector2 pointer_pos;
    if (map->GetPointerTo(m_position_on_map, sp->GetWidth() / 2, pointer_pos, heading))
    {
        sp->SetWndPos(pointer_pos);
        sp->SetHeading(heading);

        EnsureAttachedToMap(map, sp);

        Fvector2 tt = map->ConvertLocalToReal(m_position_on_map, map->BoundRect());
        Fvector ttt;
        ttt.set(tt.x, 0.0f, tt.y);

        if (IsGameTypeSingle())
        {
            float dist_to_target = Level().CurrentEntity()->Position().distance_to(ttt);
            CGameTask* task = Level().GameTaskManager().HasGameTask(this, true);
            if (task)
            {
                map->SetPointerDistance(dist_to_target);
            }

            u32 clr = sp->GetTextureColor();
            u32 a = 0xff;
            if (dist_to_target >= 0.0f && dist_to_target < 10.0f)
                a = 255;
            else if (dist_to_target >= 10.0f && dist_to_target < 50.0f)
                a = 200;
            else if (dist_to_target >= 50.0f && dist_to_target < 100.0f)
                a = 150;
            else
                a = 100;

            sp->SetTextureColor(subst_alpha(clr, a));
        }
    }
}

void CMapLocation::UpdateMiniMap(CUICustomMap* map)
{
    CMapSpot* sp = m_minimap_spot;
    if (!sp)
        return;
    if (SpotEnabled())
        UpdateSpot(map, sp);
}

void CMapLocation::UpdateLevelMap(CUICustomMap* map)
{
    CComplexMapSpot* csp = m_complex_spot;
    if (csp && SpotEnabled())
    {
        UpdateSpot(map, csp);
        return;
    }

    CMapSpot* sp = m_level_spot;
    if (sp && SpotEnabled())
    {
        UpdateSpot(map, sp);
    }
}

void CMapLocation::HighlightSpot(bool state, const Fcolor& color)
{
    CUIStatic* st = smart_cast<CUIStatic*>(m_level_spot);
    if (state)
    {
        u32 clr = color_rgba((u32)color.r, (u32)color.g, (u32)color.b, (u32)color.a);
        st->SetTextureColor(clr);
    }
    else
    {
        if (st->GetTextureColor() != 0xffffffff)
            st->SetTextureColor(0xffffffff);
    }
}

void CMapLocation::save(IWriter& stream)
{
    stream.w_stringZ(m_hint);
    stream.w_u32(m_flags.flags);
    stream.w_stringZ(m_owner_task_id);
}

void CMapLocation::load(IReader& stream)
{
    xr_string str;
    stream.r_stringZ(str);
    SetHint(str.c_str());
    m_flags.flags = stream.r_u32();

    stream.r_stringZ(str);
    m_owner_task_id = str.c_str();
}

void CMapLocation::SetHint(const shared_str& hint)
{
    if (hint == "disable_hint")
    {
        m_flags.set(eHintEnabled, FALSE);
        m_hint = "";
        return;
    }
    m_hint = hint;
};
void CMapLocation::SetSize(const float width, const float height)
{
    if (!m_level_spot)
        return;

    m_level_spot->SetSize(width, height);
};
void CMapLocation::SetTexture(LPCSTR path)
{
    if (!m_level_spot)
        return;

    string512 fullpath;
    xr_sprintf(fullpath, "ui\\%s", path);

    ui_shader shader{};
    shader->create("hud" DELIMITER "default", fullpath);

    m_level_spot->SetShader(shader);
};
void CMapLocation::SetTextureRect(Frect rect)
{
    if (!m_level_spot)
        return;

    m_level_spot->SetTextureRect(rect);
};
void CMapLocation::SetTextureOffset(float x, float y)
{
    if (!m_level_spot)
        return;

    Frect rect = m_level_spot->GetTextureRect();
    rect.x1 = x;
    rect.y1 = y;

    m_level_spot->SetTextureRect(rect);
};
void CMapLocation::SetTextureOffsetX(float x)
{
    if (!m_level_spot)
        return;

    Frect rect = m_level_spot->GetTextureRect();
    rect.x1 = x;

    Msg("SetTextureOffsetX, rect=[%.0f,%.0f,%.0f,%.0f]", rect.x1, rect.y1, rect.x2, rect.y2);

    m_level_spot->SetTextureRect(rect);
};
void CMapLocation::SetTextureOffsetY(float y)
{
    if (!m_level_spot)
        return;

    Frect rect = m_level_spot->GetTextureRect();
    rect.y1 = y;

    m_level_spot->SetTextureRect(rect);
};
void CMapLocation::SetColor(u32 color)
{
    if (!m_level_spot)
        return;

    m_level_spot->SetTextureColor(color);
};

// The hint provider of a location is called at most this often, real time (CMapLocation::GetHint)
constexpr u32 kHintPullPeriodMs = 400;

pcstr CMapLocation::GetHint() const
{
    if (!HintEnabled())
    {
        return nullptr;
    }
    // A location is never a const object: GetHint is const for its readers only. m_pulling_hint: the provider itself
    // asks this hint (CMapLocation:GetHint) - the last text, no second call
    if (m_hint_provider.size() && !m_pulling_hint)
    {
        // At most once per kHintPullPeriodMs of real time: a text that changes on every call (a timer) must not
        // change the size of the hint window on every show, and the PDA may show it several times a frame
        CMapLocation* self = const_cast<CMapLocation*>(this);
        const u32 now = Device.dwTimeContinual;
        if (!m_hint_pulled || now - m_hint_pull_time >= kHintPullPeriodMs)
        {
            self->m_hint_pulled = true;
            self->m_hint_pull_time = now;
            self->PullHint();
        }
    }
    if (!HintEnabled())
        return nullptr; // the provider called SetHint("disable_hint") / map_change_spot_hint of this spot
    return StringTable().translate(m_hint).c_str();
};

void CMapLocation::SetHintProvider(pcstr function)
{
    m_hint_provider = function && function[0] ? function : nullptr;
    m_hint_pulled = false; // the next GetHint calls the (new) provider at once
}

namespace
{
// The failed calls of hint providers in the log: at most this many lines a run
constexpr u32 kHintProviderLogLines = 20;
u32 g_hint_provider_log_lines = 0;

void LogHintProvider(pcstr function, u16 id, pcstr message)
{
    if (g_hint_provider_log_lines >= kHintProviderLogLines)
        return;
    ++g_hint_provider_log_lines;
    Msg("! map spot hint provider '%s' (object %u): %s%s", function, static_cast<u32>(id), message,
        g_hint_provider_log_lines == kHintProviderLogLines ? " (further errors are not logged)" : "");
}
} // namespace

void CMapLocation::PullHint()
{
    // The UI thread outside of any Lua call (the mouse of the map, the properties box): the main state. Lua of the
    // Game thread must not run at the same time (the UI frame runs on main before the Game thread is kicked)
    VERIFY(!XRay::Engine::IsGameThreadRunning() || XRay::Engine::IsGameLogicThread());
    CScriptEngine* engine = GEnv.ScriptEngine;
    lua_State* L = engine ? engine->lua() : nullptr;
    if (!L || !lua_checkstack(L, 4))
        return;
    // A copy: the provider may set another provider of this spot (map_set_spot_hint_provider) during the call
    const shared_str function_name = m_hint_provider;
    luabind::object function;
    // function_object loads the script of the namespace when needed, the same path as the engine's own calls
    if (!engine->function_object(function_name.c_str(), function, LUA_TFUNCTION))
    {
        LogHintProvider(function_name.c_str(), m_objectID, "no such function");
        return;
    }
    const int top = lua_gettop(L);
    function.push(L);
    lua_pushnumber(L, static_cast<lua_Number>(m_objectID));
    // The provider may remove this location (map_remove_object_spot / map_set_object_spot): CMapManager::Destroy
    // only queues it till the next CMapManager::Update, so `this` stays valid here; the callers check Released()
    m_pulling_hint = true;
    const int status = lua_pcall(L, 1, 1, 0);
    m_pulling_hint = false;
    if (status != 0)
    {
        LogHintProvider(function_name.c_str(), m_objectID, lua_isstring(L, -1) ? lua_tostring(L, -1) : "an error");
        lua_settop(L, top);
        return;
    }
    // lua_type, not lua_isstring: a number answer is a bug of the provider, not a text. The answer is plain text, not
    // SetHint: "disable_hint" from a provider must not switch the hint off for good (the flag goes to the save)
    if (lua_type(L, -1) == LUA_TSTRING)
        m_hint = lua_tostring(L, -1);
    else
        LogHintProvider(function_name.c_str(), m_objectID, "the answer is not a string");
    lua_settop(L, top);
}

CMapSpotPointer* CMapLocation::GetSpotPointer(CMapSpot* sp)
{
    R_ASSERT1_CURE(sp, return nullptr);

    if (!PointerEnabled())
        return NULL;

    if (sp == m_level_spot)
        return m_level_spot_pointer;
    else if (sp == m_minimap_spot)
        return m_minimap_spot_pointer;
    else if (sp == m_complex_spot)
        return m_complex_spot_pointer;

    return NULL;
}

CMapSpot* CMapLocation::GetSpotBorder(CMapSpot* sp)
{
    R_ASSERT1_CURE(sp, return nullptr);

    auto& uiXml = CMapManager::m_uiSpotXml;
    if (PointerEnabled())
    {
        if (sp == m_level_spot)
        {
            if (NULL == m_level_map_spot_border)
            {
                m_level_map_spot_border = xr_new<CMapSpot>(this);
                m_level_map_spot_border->Load(uiXml, m_spot_border_names[0].c_str());
            }
            return m_level_map_spot_border;
        }
        else if (sp == m_minimap_spot)
        {
            if (NULL == m_mini_map_spot_border)
            {
                m_mini_map_spot_border = xr_new<CMapSpot>(this);
                m_mini_map_spot_border->Load(uiXml, m_spot_border_names[2].c_str());
            }
            return m_mini_map_spot_border;
        }
        else if (sp == m_complex_spot)
        {
            if (NULL == m_complex_spot_border)
            {
                m_complex_spot_border = xr_new<CMapSpot>(this);
                m_complex_spot_border->Load(uiXml, m_spot_border_names[4].c_str());
            }
            return m_complex_spot_border;
        }
    }
    else
    { // inactive state
        if (sp == m_level_spot)
        {
            if (NULL == m_level_map_spot_border_na && m_spot_border_names[1].size())
            {
                m_level_map_spot_border_na = xr_new<CMapSpot>(this);
                m_level_map_spot_border_na->Load(uiXml, m_spot_border_names[1].c_str());
            }
            return m_level_map_spot_border_na;
        }
        else if (sp == m_minimap_spot)
        {
            if (NULL == m_mini_map_spot_border_na && m_spot_border_names[3].size())
            {
                m_mini_map_spot_border_na = xr_new<CMapSpot>(this);
                m_mini_map_spot_border_na->Load(uiXml, m_spot_border_names[3].c_str());
            }
            return m_mini_map_spot_border_na;
        }
        else if (sp == m_complex_spot)
        {
            if (NULL == m_complex_spot_border_na && m_spot_border_names[5].size())
            {
                m_complex_spot_border_na = xr_new<CMapSpot>(this);
                m_complex_spot_border_na->Load(uiXml, m_spot_border_names[5].c_str());
            }
            return m_complex_spot_border_na;
        }
    }

    return NULL;
}

Fvector2 CMapLocation::SpotSize()
{
    return m_level_spot->GetWndSize();
}

CRelationMapLocation::CRelationMapLocation(const shared_str& type, u16 object_id, u16 pInvOwnerActorID)
    : CMapLocation(type.c_str(), object_id), m_last_relation()
{
    m_curr_spot_name = type;
    m_pInvOwnerActorID = pInvOwnerActorID;
    m_b_visible = false;
    m_b_minimap_visible = true;
    m_b_levelmap_visible = true;
}

bool CRelationMapLocation::Update(const shared_str& current_level)
{
    if (false == inherited::Update(current_level))
        return false;

    bool bAlive = true;

    m_last_relation = ALife::eRelationTypeFriend;

    if (m_owner_se_object)
    {
        CSE_ALifeTraderAbstract* pEnt = NULL;
        CSE_ALifeTraderAbstract* pAct = NULL;
        pEnt = smart_cast<CSE_ALifeTraderAbstract*>(m_owner_se_object);
        pAct = smart_cast<CSE_ALifeTraderAbstract*>(ai().alife().objects().object(m_pInvOwnerActorID, true));
        if (!pEnt || !pAct)
            return false;

        m_last_relation = RELATION_REGISTRY().GetRelationType(pEnt, pAct);
        CSE_ALifeCreatureAbstract* pCreature = smart_cast<CSE_ALifeCreatureAbstract*>(m_owner_se_object);
        if (pCreature) // maybe trader ?
            bAlive = pCreature->g_Alive();
    }
    else
    {
        CInventoryOwner* pEnt = NULL;
        CInventoryOwner* pAct = NULL;

        pEnt = smart_cast<CInventoryOwner*>(Level().Objects.net_Find(m_objectID));
        pAct = smart_cast<CInventoryOwner*>(Level().Objects.net_Find(m_pInvOwnerActorID));
        if (!pEnt || !pAct)
            return false;

        m_last_relation = RELATION_REGISTRY().GetRelationType(pEnt, pAct);
        CEntityAlive* pEntAlive = smart_cast<CEntityAlive*>(pEnt);
        if (pEntAlive)
            bAlive = !!pEntAlive->g_Alive();
    }
    // Stock human GPS reads the hidden Actor's faction via the registry.
    // In a controlled body the actual living NPC relation takes precedence.
    // Keep offline/unrelated and ordinary-human map handling unchanged.
    const auto* host=(g_actor && g_actor->ID()==m_pInvOwnerActorID &&
        !mutant_evolution::controller_transition())?mutant_evolution::weapon_body(*g_actor):nullptr;
    if(host)
        if(auto* npc=smart_cast<CEntityAlive*>(Level().Objects.net_Find(m_objectID));npc && npc!=host && npc->g_Alive())
            m_last_relation=npc->tfGetRelationType(host);
    shared_str sname;

    if (bAlive == false)
        sname = "deadbody_location";
    else
        sname = RELATION_REGISTRY().GetSpotName(m_last_relation);

    if (m_curr_spot_name != sname)
    {
        LoadSpot(sname.c_str());
        m_curr_spot_name = sname;
    }
    // update visibility
    bool vis_res = true;
    if (m_last_relation == ALife::eRelationTypeEnemy || m_last_relation == ALife::eRelationTypeWorstEnemy)
    {
        IGameObject* _object_ = Level().Objects.net_Find(m_objectID);
        if (_object_)
        {
            CEntityAlive* ea = smart_cast<CEntityAlive*>(_object_);
            if (ea && !ea->g_Alive())
                vis_res = true;
            else
            {
                const CGameObject* pObj = smart_cast<const CGameObject*>(_object_);
                CActor* pAct = smart_cast<CActor*>(Level().Objects.net_Find(m_pInvOwnerActorID));
                if (!pObj || !pAct)
                {
                    vis_res = false;
                }
                else
                {
                    if(host)
                    {
                        // Only already registered relation contacts, within the
                        // ordinary minimap radius. The hidden Actor's vision
                        // is unavailable, and a new collision query is unsafe
                        // in the map manager's parallel update.
                        vis_res=host->Position().distance_to_sqr(pObj->Position())<=50.f*50.f;
                    }
                    else
                    {
                    CHelmet* helm = smart_cast<CHelmet*>(pAct->inventory().ItemFromSlot(HELMET_SLOT));
                    if (helm && helm->m_fShowNearestEnemiesDistance)
                    {
                        if (pAct->Position().distance_to(pObj->Position()) < helm->m_fShowNearestEnemiesDistance)
                            vis_res = true;
                        else
                            vis_res = Actor()->memory().visual().visible_now(pObj);
                    }
                    else
                        vis_res = Actor()->memory().visual().visible_now(pObj);
                    }
                }
            }
        }
        else
            vis_res = false;
    }

    if (bAlive == false)
    {
        IGameObject* _object_ = Level().Objects.net_Find(m_objectID);
        if (_object_)
        {
            const CGameObject* pObj = smart_cast<const CGameObject*>(_object_);
            CActor* pAct = smart_cast<CActor*>(Level().Objects.net_Find(m_pInvOwnerActorID));
            if (!pObj || !pAct)
                vis_res = false;
            else if (/*pAct->Position().distance_to_sqr(pObj->Position()) < 100.0F && */ abs(
                         pObj->Position().y - pAct->Position().y) < 3.0f)
                vis_res = true;
            else
                vis_res = false;
        }
        else
            vis_res = false;
    }

    if(host && host->ID()==m_objectID)vis_res=false;
    if (m_b_visible == false && vis_res == true)
        m_minimap_spot->ResetXformAnimation();

    m_b_visible = vis_res;

    if (m_b_visible)
    {
        m_b_minimap_visible = true;
        m_b_levelmap_visible = true;

        // The other locations of the object (HideSpotsCoveredBy) are matched by CMapManager::Update in one pass over
        // all locations after they are updated, instead of a pass over all locations per relation location
        Level().MapManager().QueueRelationSpotCheck(this);
    }

    return true;
}

void CRelationMapLocation::HideSpotsCoveredBy(CMapLocation* other)
{
    if (other == this)
        return;

    m_b_minimap_visible = m_b_minimap_visible && (other->MiniMapSpot() == nullptr);
    m_b_levelmap_visible = m_b_levelmap_visible && (other->LevelMapSpot() == nullptr);
}

void CRelationMapLocation::UpdateMiniMap(CUICustomMap* map)
{
    if (IsVisible() && m_b_minimap_visible)
        inherited::UpdateMiniMap(map);
}

void CRelationMapLocation::UpdateLevelMap(CUICustomMap* map)
{
    if (IsVisible() && m_b_levelmap_visible)
        inherited::UpdateLevelMap(map);
}

#ifdef DEBUG
void CRelationMapLocation::Dump()
{
    inherited::Dump();
    Msg("--CRelationMapLocation m_curr_spot_name=[%s]", m_curr_spot_name.c_str());
}
#endif
