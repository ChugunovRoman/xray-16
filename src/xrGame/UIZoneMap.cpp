#include "StdAfx.h"
#include "xrUICore/Static/UIStatic.h"
#include "xrUICore/UITheme.h"
#include "bodycam_motion.h"
#include "UIZoneMap.h"
#include "MutantEvolution.h"
#include "CustomMonster.h"
#include "entity_alive.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/monsters/basemonster/base_monster.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"
#include "xrEngine/StringTable/StringTable.h"
#include "CommandMode.h"
#include "UIGameCustom.h"
#include "map_spot.h"
#include "map_location.h"

#include "InfoPortion.h"
#include "PDA.h"

#include "Grenade.h"
#include "Level.h"
#include "game_cl_base.h"

#include "Actor.h"
#include "ai_space.h"
#include "xrAICore/Navigation/game_graph.h"

#include "ui/UIMap.h"
#include "ui/UIXmlInit.h"
#include "ui/UIHelper.h"
#include "ui/UIInventoryUtilities.h"
//////////////////////////////////////////////////////////////////////////

namespace
{
    shared_str evolution_sector_level;
    u8 evolution_sector_submap=u8(-1);

    // Independent GPS child in the evolution dialog. Never reads the player's PDA,
    // settings, quest locations, ordinary HUD appearance, or its contact counter.
    class CUIEvolutionGPS final : public CUIWindow
    {
        CUIStatic* m_frame{};
        CUIMiniMap* m_map{};
        CUIStatic* m_player{};
        CUIStatic* m_clock{};
        CUIStatic* m_count{};
        xr_vector<CUIStatic*> m_marks;
        int m_displayed=0;
        Frect m_local_map{};
        shared_str m_level;
        u8 m_submap=u8(-1);
        float m_k=-1.f;
        float m_zoom=0.f;
        u32 m_next_scan=0;
        struct Contact { u16 id; shared_str name; };
        xr_vector<Contact> m_contacts;

        void clear_marks()
        {
            m_displayed=0;
            for(auto* marker:m_marks)marker->Show(false);
        }
        CUIStatic* make_static(CUIXml& xml,pcstr name)
        {
            auto* p=xr_new<CUIStatic>(name);
            CUIXmlInit::InitStatic(xml,name,0,p);
            p->SetAutoDelete(true);AttachChild(p);p->Enable(false);
            return p;
        }
        void layout()
        {
            const float k=UI().get_current_kx();
            if(fsimilar(k,m_k))return;
            m_k=k;
            constexpr float side=174.f;
            SetAlignment(waNone);
            SetWndRect(Frect().set(18.f*k,768.f-18.f-side,(18.f+side)*k,768.f-18.f));
            m_frame->SetWndRect(Frect().set(0.f,0.f,side*k,side));
            m_local_map.set(10.f*k,7.f,162.f*k,159.f);
            m_clock->SetWndRect(Frect().set(11.f*k,158.f,77.f*k,173.f));
            m_count->SetWndRect(Frect().set(77.f*k,158.f,163.f*k,173.f));
            m_player->SetWndSize(Fvector2().set(8.f*k,10.f));
            m_player->SetWndPos(Fvector2().set((86.f-4.f)*k,83.f-5.f));
            m_level="";
        }
        void setup_map()
        {
            m_level=Level().name();
            m_map->Initialize(m_level,"hud" DELIMITER "default");
            m_map->SetTextureColor(color_rgba(181,156,147,230));
            // Same real native map zoom as UIZoneMap::SetupCurrentMap.
            m_zoom=m_local_map.width()/100.f;
            const auto* name=m_level.c_str();
            if(pGameIni->section_exist(name))
            {
                if(pGameIni->line_exist(name,"minimap_zoom"))m_zoom*=pGameIni->r_float(name,"minimap_zoom");
            }
            else if(g_pGameLevel->pLevel->section_exist("minimap_zoom"))
                m_zoom*=g_pGameLevel->pLevel->r_float("minimap_zoom","value");
            m_map->SetWndSize(Fvector2().set(m_map->BoundRect().width()*m_zoom,m_map->BoundRect().height()*m_zoom));
            m_submap=u8(-1);m_contacts.clear();m_next_scan=0;
        }
        void apply_submap()
        {
            const u8 submap=evolution_sector_level==m_level?evolution_sector_submap:u8(-1);
            if(submap==m_submap)return;
            m_submap=submap;
            string_path name;
            if(m_submap==u8(-1))xr_strcpy(name,m_map->m_texture.c_str());
            else xr_sprintf(name,"%s#%d",m_map->m_texture.c_str(),m_submap);
            m_map->InitTextureEx(name,m_map->m_shader_name.c_str());
        }
        bool in_map(const Fvector& position,Fvector2& local)
        {
            local=m_map->ConvertRealToLocal(Fvector2().set(position.x,position.z),true);
            Fvector2 abs_map,abs_root;m_map->GetAbsolutePos(abs_map);GetAbsolutePos(abs_root);
            local.add(abs_map);local.sub(abs_root);
            // Keep each actual marker entirely within the square native map clip.
            return local.x>m_local_map.x1+2.f*m_k&&local.x<m_local_map.x2-2.f*m_k&&
                   local.y>m_local_map.y1+2.f&&local.y<m_local_map.y2-2.f;
        }
        void scan(CCustomMonster& body)
        {
            if(Device.dwTimeGlobal<m_next_scan)return;
            m_next_scan=Device.dwTimeGlobal+200;
            m_contacts.clear();
            const float visible_radius=.75f*std::max(m_local_map.width(),m_local_map.height())/std::max(.01f,m_zoom);
            xr_vector<IGameObject*> nearby;
            Level().ObjectSpace.GetNearest(nearby,body.Position(),visible_radius,&body);
            for(auto* object:nearby)
            {
                auto* npc=smart_cast<CEntityAlive*>(object);
                if(!npc||npc==&body||npc==g_actor||!npc->g_Alive()||npc->getDestroy())continue;
                if(!smart_cast<CAI_Stalker*>(npc)&&!smart_cast<CBaseMonster*>(npc))continue;
                m_contacts.push_back({npc->ID(),npc->cName()});
            }
        }
        CUIStatic* marker_at(size_t index)
        {
            while(index>=m_marks.size())
            {
                auto* marker=xr_new<CUIStatic>("Evolution GPS contact");
                marker->InitTexture("ui_minimap_point");
                marker->SetStretchTexture(true);marker->SetAutoDelete(true);
                marker->Enable(false);AttachChild(marker);
                m_marks.push_back(marker);
            }
            return m_marks[index];
        }

    public:
        CUIEvolutionGPS():CUIWindow("Evolution GPS")
        {
            CUIXml xml;xml.Load(CONFIG_PATH,UI_PATH,UI_PATH_DEFAULT,"gw_mutant_evolution.xml");
            m_frame=make_static(xml,"mutant_gps:panel");
            m_map=xr_new<CUIMiniMap>();AttachChild(m_map);
            m_map->SetAutoDelete(true);m_map->Enable(false);
            m_map->SetRounded(false);m_map->EnableHeading(true);
            // Locked disables CUIMiniMap::UpdateSpots only, retaining the exact
            // native level/heading texture transform and scissor.
            m_map->SetLocked(true);
            m_player=make_static(xml,"mutant_gps:player");
            m_player->SetCustomDraw(true);
            m_clock=make_static(xml,"mutant_gps:clock");
            m_count=make_static(xml,"mutant_gps:contacts");
            SetAutoDelete(true);Enable(false);layout();Show(false);
        }
        pcstr GetDebugType() override {return "CUIEvolutionGPS";}
        int ContactCount() const {return m_displayed;}
        void Draw() override
        {
            CUIWindow::Draw();
            // The player marker stays above nearby overlapping NPC markers.
            m_player->Draw();
        }
        void Update() override
        {
            auto* object=mutant_evolution::body();
            auto* body=object?smart_cast<CCustomMonster*>(&object->object()):nullptr;
            if(!g_pGameLevel||!body||!body->g_Alive()){clear_marks();return;}
            layout();
            if(m_level!=Level().name())setup_map();
            if(m_map->BoundRect().width()<=EPS||m_map->BoundRect().height()<=EPS){clear_marks();return;}
            apply_submap();
            Fvector2 abs;GetAbsolutePos(abs);
            Frect work=m_local_map;work.add(abs.x,abs.y);m_map->WorkingArea().set(work);
            m_map->SetActivePoint(body->Position());
            float h,p;Device.vCameraDirection.getHP(h,p);m_map->SetHeading(-h);
            scan(*body);
            size_t displayed=0;
            for(const auto& entry:m_contacts)
            {
                auto* npc=smart_cast<CEntityAlive*>(Level().Objects.net_Find(entry.id));
                if(!npc||npc->cName()!=entry.name||!npc->g_Alive()||npc->getDestroy())continue;
                Fvector2 local;if(!in_map(npc->Position(),local))continue;
                auto* marker=marker_at(displayed++);
                marker->SetWndRect(Frect().set(local.x-2.f*m_k,local.y-2.f,local.x+2.f*m_k,local.y+2.f));
                marker->SetTextureColor(body->is_relation_enemy(npc)?color_rgba(226,58,55,255):color_rgba(153,195,153,245));
                marker->Show(true);
            }
            for(size_t i=displayed;i<m_marks.size();++i)m_marks[i]->Show(false);
            m_displayed=int(displayed);
            m_clock->SetText(GetGameTimeAsString(InventoryUtilities::etpTimeToMinutes).c_str());
            string32 count;
            xr_sprintf(count,"%s %u",CStringTable().translate("gw_evo_gps_contacts").c_str(),u32(displayed));
            m_count->SetText(count);
            CUIWindow::Update();
        }
    };
}

CUIWindow* CreateEvolutionGPS(CUIWindow* parent)
{
    if(!parent||!g_pGameLevel)return nullptr;
    auto* gps=xr_new<CUIEvolutionGPS>();
    parent->AttachChild(gps);
    return gps; // parent owns it, Lua receives a borrowed CUIWindow
}

int EvolutionGPSContactCount(CUIWindow* window)
{
    if(!window||xr_strcmp(window->GetDebugType(),"CUIEvolutionGPS")!=0)return -1;
    return static_cast<CUIEvolutionGPS*>(window)->ContactCount();
}

void CUIZoneMap::Init(bool motionIconAttached)
{
    ZoneScoped;

    CUIXml uiXml;
    uiXml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "zone_map.xml");

    CUIXmlInit::InitStatic(uiXml, "minimap:background", 0, &m_background);
    CUIXmlInit::InitStatic(uiXml, "minimap:level_frame", 0, &m_clipFrame);
    CUIXmlInit::InitStatic(uiXml, "minimap:center", 0, &m_center);

    m_clock_wnd = UIHelper::CreateStatic(uiXml, "minimap:clock_wnd", &m_background, false);

    if (IsGameTypeSingle())
    {
        m_pointerDistanceText = UIHelper::CreateStatic(uiXml, "minimap:background:dist_text", &m_background, false);
    }

    m_activeMap = xr_new<CUIMiniMap>();
    m_clipFrame.AttachChild(m_activeMap);
    m_activeMap->SetAutoDelete(true);
    m_activeMap->EnableHeading(true);

    m_activeMap->SetRounded(motionIconAttached);

    CUIXmlInit::InitStatic(uiXml, "minimap:compass", 0, &m_compass);
    m_background.AttachChild(&m_compass);

    m_clipFrame.AttachChild(&m_center);

    m_Counter_text.SetText("");
    visible = true;

    Fvector2 temp;
    const float k = UI().get_current_kx();

    if (motionIconAttached)
    {
        temp = m_clipFrame.GetWndSize();
        temp.y *= UI_BASE_HEIGHT * k;
        temp.x = temp.y / k;
        m_clipFrame.SetWndSize(temp);

        temp = m_clipFrame.GetWndPos();
        m_clipFrame.SetWndPos(temp.mul(UI_BASE_HEIGHT));
    }

    if (motionIconAttached)
    {
        m_background.SetHeight(m_background.GetHeight() * UI_BASE_HEIGHT);
        m_background.SetWidth(m_background.GetHeight() * k);

        m_clipFrame.GetWndRect().getcenter(temp);
        m_background.SetWndPos(temp);
    }

    temp = m_clipFrame.GetWndSize();
    m_center.SetWndPos(temp.div(2.0f));

    if (motionIconAttached)
    {
        temp = m_compass.GetWndPos();
        temp.mul(m_background.GetWndSize());
        m_compass.SetWndPos(temp);
    }

    if (m_clock_wnd && motionIconAttached)
    {
        temp = m_clock_wnd->GetWndPos();
        temp.mul(m_background.GetWndSize());
        m_clock_wnd->SetWndPos(temp);
    }

    if (IsGameTypeSingle())
    {
        CUIXmlInit::InitStatic(uiXml, "minimap:static_counter", 0, &m_Counter);
        m_background.AttachChild(&m_Counter);
        CUIXmlInit::InitStatic(uiXml, "minimap:static_counter:text_static", 0, &m_Counter_text);
        m_Counter.AttachChild(&m_Counter_text);

        if (motionIconAttached)
        {
            temp = m_Counter.GetWndPos();
            temp.mul(m_background.GetWndSize());
            m_Counter.SetWndPos(temp);
        }
    }
    m_motionAttached=motionIconAttached;
    CUIWindow* windows[]={&m_background,&m_clipFrame,&m_Counter,&m_Counter_text,&m_compass,m_clock_wnd};
    for(int i=0;i<6;++i)if(windows[i])
    {
        const Fvector2 pos=windows[i]->GetWndPos(),size=windows[i]->GetWndSize();
        m_originalRects[i].set(pos.x,pos.y,pos.x+size.x,pos.y+size.y);
        m_originalAlignments[i]=windows[i]->GetAlignment();
    }
    m_originalTexture=uiXml.Read("minimap:background:texture",0,"ui_inGame2_Radar_main_window");
    if (m_clock_wnd)
    {
        auto* clock = m_clock_wnd->TextItemControl();
        m_clockColor = clock->GetUnstyledTextColor();
        m_clockFont = clock->GetUnstyledFont();
        m_clockVAlign = clock->GetVTextAlignment();
        m_clockAlign = clock->GetTextAlignment();
    }
    auto* counter = m_Counter_text.TextItemControl();
    m_counterColor = counter->GetUnstyledTextColor();
    m_counterFont = counter->GetUnstyledFont();
    m_counterVAlign = counter->GetVTextAlignment();
    m_counterAlign = counter->GetTextAlignment();

    UITheme::Bind(m_background, "minimap", "", "background");
    UITheme::Bind(m_compass, "minimap", "", "compass");
    if (IsGameTypeSingle())
    {
        UITheme::Bind(m_Counter, "minimap", "", "static_counter");
        UITheme::Bind(m_Counter_text, "minimap", "", "counter_text");
    }
    UITheme::Named(m_clock_wnd, "minimap", "clock_wnd");
    UITheme::Named(m_pointerDistanceText, "minimap", "dist_text");
    for (auto& edge : m_commandEdges)
        UITheme::Bind(edge, "minimap", "", "command_edge");

    m_background.AttachChild(&m_bodycamContacts);m_bodycamContacts.Show(false);
    m_bodycamLamp.SetStretchTexture(true);
    m_background.AttachChild(&m_bodycamLamp);
    m_bodycamLamp.Show(false);
}

void CUIZoneMap::Render()
{
    ApplyBodycamStyle();
    if(m_bodycamStyle && !command_mode::active())
    {
        auto* actor=smart_cast<CActor*>(Level().CurrentViewEntity());
        if(!actor || !actor->g_Alive() || CurrentGameUI()->TopInputReceiver() || Device.Paused())return;
    }
    if (!visible)
        return;

    m_clipFrame.Draw();
    if (m_commandStyle && !m_commandRound)
    {
        for (auto &edge : m_commandEdges)
            edge.Draw();
    }
    else if (!m_commandStyle && !m_aureliusStyle) m_background.Draw();
}

void CUIZoneMap::Update()
{
    ApplyBodycamStyle();
    const auto* pActor = smart_cast<CActor*>(Level().CurrentViewEntity());
    if (!pActor)
        return;
    auto* host=smart_cast<const CAI_Stalker*>(mutant_evolution::weapon_body(*pActor));
    if (mutant_evolution::controller_transition()) host=nullptr;
    if (command_mode::active())
    {
        UpdateRadar(command_mode::camera_position());
        float heading, pitch;
        command_mode::camera_direction().getHP(heading, pitch);
        SetHeading(-heading);
        return;
    }

    if ((m_bodycamStyle || !(Device.dwFrame % 20)) && IsGameTypeSingle())
    {
        string16 text_str;
        xr_strcpy(text_str, sizeof(text_str), "");

        {
            CPda* pda=host?host->GetPDA():pActor->GetPDA();
            const u32 cn = pda ? pda->ActiveContactsNum() : 0;
            if(m_bodycamStyle)
            {
                if(m_lastContacts!=~0u && m_lastContacts!=cn)m_blinkUntil=Device.fTimeGlobal+.8f;
                m_lastContacts=cn;
                xr_sprintf(text_str,sizeof(text_str),"%u",cn);
            }
            else if (cn > 0)
            {
                xr_sprintf(text_str, sizeof(text_str), "%d", cn);
            }
        }
        m_Counter_text.SetText(text_str);
    }

    if(m_bodycamStyle)
    {
        const bool flash=Device.fTimeGlobal<m_blinkUntil && fmodf(Device.fTimeGlobal*8.f,1.f)<.5f;
        const u32 light=flash?255:28;
        m_bodycamLamp.SetTextureColor(color_rgba(light,0,0,255));
    }
    // In possessed human mode this is the actual host's position/heading,
    // not the invisible actor anchor or the offset third-person camera.
    UpdateRadar(host?host->Position():Device.vCameraPosition);
    float h, p;
    if (host) host->Direction().getHP(h,p);else Device.vCameraDirection.getHP(h,p);
    SetHeading(-h);

    if (m_clock_wnd)
    {
        m_clock_wnd->SetText(GetGameTimeAsString(InventoryUtilities::etpTimeToMinutes).c_str());
    }
}

void CUIZoneMap::SetHeading(float angle)
{
    m_activeMap->SetHeading(angle);
    m_compass.SetHeading(angle);
};

void CUIZoneMap::UpdateRadar(Fvector pos)
{
    m_clipFrame.Update();
    m_background.Update();
    m_activeMap->SetActivePoint(pos);

    if (m_pointerDistanceText)
    {
        if (m_activeMap->GetPointerDistance() > 0.5f)
        {
            string64 str;
            xr_sprintf(str, "%.0f m", m_activeMap->GetPointerDistance());
            m_pointerDistanceText->SetText(str);
        }
        else
        {
            m_pointerDistanceText->SetText("");
        }
    }
}

bool CUIZoneMap::ZoomIn() { return true; }
bool CUIZoneMap::ZoomOut() { return true; }

bool CUIZoneMap::CommandPick(float x, float y, Fvector& position, u16& object_id)
{
    object_id=u16(-1);
    if (!command_mode::active() || !command_mode::expanded() || !m_commandRound || !_valid(x) || !_valid(y))return false;
    Frect frame;
    m_clipFrame.GetAbsoluteRect(frame);
    const Fvector2 cursor{x*1024.f,y*768.f};
    const float nx=(cursor.x-(frame.x1+frame.x2)*.5f)/(frame.width()*.5f);
    const float ny=(cursor.y-(frame.y1+frame.y2)*.5f)/(frame.height()*.5f);
    if(_abs(nx)>1.f || _abs(ny)>1.f)return false;
    const Fvector camera=command_mode::camera_position();
    const Fvector2 origin=m_activeMap->ConvertRealToLocal(Fvector2().set(camera.x,camera.z),true);
    Fvector2 ex=m_activeMap->ConvertRealToLocal(Fvector2().set(camera.x+1.f,camera.z),true);
    Fvector2 ez=m_activeMap->ConvertRealToLocal(Fvector2().set(camera.x,camera.z+1.f),true);
    ex.sub(origin);ez.sub(origin);
    Fvector2 map_pos;
    m_activeMap->GetAbsolutePos(map_pos);
    const float dx=cursor.x-map_pos.x-origin.x,dy=cursor.y-map_pos.y-origin.y;
    const float determinant=ex.x*ez.y-ex.y*ez.x;
    if(_abs(determinant)<EPS_L)return false;
    position.set(camera.x+(dx*ez.y-dy*ez.x)/determinant,camera.y,camera.z+(ex.x*dy-ex.y*dx)/determinant);
    const Fvector down{0.f,-1.f,0.f};
    Fvector ray=position;ray.y+=512.f;
    collide::rq_result hit;
    if(!Level().ObjectSpace.RayPick(ray,down,1024.f,collide::rqtStatic,hit,nullptr))return false;
    position.y=ray.y-hit.range;
    // Only already attached, visible radar spots are selectable: no new enemy
    // discovery or world-wide NPC scan is introduced by clicking the minimap.
    const float scale=_min(float(Device.dwWidth)/2560.f,float(Device.dwHeight)/1440.f);
    float best=14.f*scale;
    for(auto *child:m_activeMap->GetChildWndList())
    {
        auto *spot=smart_cast<CMiniMapSpot *>(child);
        if(!spot || !spot->IsShown())continue;
        Frect rect;spot->GetAbsoluteRect(rect);
        const float ax=(cursor.x-(rect.x1+rect.x2)*.5f)*Device.dwWidth/1024.f;
        const float ay=(cursor.y-(rect.y1+rect.y2)*.5f)*Device.dwHeight/768.f;
        const float distance=_sqrt(ax*ax+ay*ay);
        if(distance<best){best=distance;object_id=spot->MapLocation()->ObjectID();}
    }
    return true;
}

void CUIZoneMap::SetupCurrentMap()
{
    m_activeMap->Initialize(Level().name(), "hud" DELIMITER "default");

    Frect r;
    m_clipFrame.GetAbsoluteRect(r);
    m_activeMap->WorkingArea().set(r);

    Fvector2 wnd_size;
    float zoom_factor = float(m_clipFrame.GetWidth()) / 100.0f;

    cpcstr ln = Level().name().c_str();
    if (pGameIni->section_exist(ln))
    {
        if (pGameIni->line_exist(ln, "minimap_zoom"))
            zoom_factor *= pGameIni->r_float(ln, "minimap_zoom");
    }
    else if (g_pGameLevel->pLevel->section_exist("minimap_zoom"))
    {
        zoom_factor *= g_pGameLevel->pLevel->r_float("minimap_zoom", "value");
    }
    wnd_size.x = m_activeMap->BoundRect().width() * zoom_factor;
    wnd_size.y = m_activeMap->BoundRect().height() * zoom_factor;
    m_activeMap->SetWndSize(wnd_size);
}

void CUIZoneMap::OnSectorChanged(IRender_Sector::sector_id_t sector)
{
    if(evolution_sector_level!=Level().name())
    {
        evolution_sector_level=Level().name();evolution_sector_submap=u8(-1);
    }
    if (!g_pGameLevel->pLevel->section_exist("sub_level_map"))
        return;
    u8 map_idx = u8(-1);
    string64 s_sector;
    xr_sprintf(s_sector, "%zd", sector);

    if (!g_pGameLevel->pLevel->line_exist("sub_level_map", s_sector))
        return;

    map_idx = g_pGameLevel->pLevel->r_u8("sub_level_map", s_sector);
    evolution_sector_submap=map_idx;
    if (m_current_map_idx == map_idx)
        return;

    m_current_map_idx = map_idx;

    string_path sub_texture;
    xr_sprintf(sub_texture, "%s#%d", m_activeMap->m_texture.c_str(), m_current_map_idx);

    if (map_idx == u8(-1))
        xr_sprintf(sub_texture, "%s", m_activeMap->m_texture.c_str());

    m_activeMap->InitTextureEx(sub_texture, m_activeMap->m_shader_name.c_str());
}

void CUIZoneMap::Counter_ResetClrAnimation() { m_Counter_text.ResetColorAnimation(); }

void CUIZoneMap::ApplyBodycamStyle()
{
    const auto* actor=g_pGameLevel && g_pGameLevel->bReady?smart_cast<const CActor*>(Level().CurrentViewEntity()):nullptr;
    const bool humanHost=actor && mutant_evolution::weapon_body(*actor) && !mutant_evolution::controller_transition();
    const bool active=gw_bodycam_motion::hud_active() && !humanHost;
    const float k=UI().get_current_kx();
    if (command_mode::active())
    {
        const bool expanded=command_mode::expanded();
        if (expanded!=m_commandExpanded)
        {
            m_commandExpanded=expanded;
            m_commandFrom=m_commandSlide;
            m_commandAt=Device.dwTimeContinual;
        }
        const float t=clampr(float(Device.dwTimeContinual-m_commandAt)/380.f,0.f,1.f);
        const float remaining=1.f-t;
        m_commandSlide=m_commandFrom+((expanded?1.f:0.f)-m_commandFrom)*(1.f-remaining*remaining*remaining);
        const bool round=expanded || m_commandSlide>.001f;
        const bool reset=!m_commandStyle || round!=m_commandRound || !fsimilar(k,m_bodycamK);
        if (!m_commandStyle)m_commandVisible=visible;
        m_commandStyle = true;
        m_commandRound=round;
        const float scale=_min(float(Device.dwWidth)/2560.f,float(Device.dwHeight)/1440.f);
        const float sx=1024.f*scale/Device.dwWidth,sy=768.f*scale/Device.dwHeight;
        const float x=(round?28.f:48.f)*sx;
        const float y=round?768.f-(370.f-490.f*(1.f-m_commandSlide))*sy:48.f*sy;
        const float w=(round?344.f:300.f)*sx,h=(round?344.f:300.f)*sy;
        m_clipFrame.SetAlignment(waNone);
        m_clipFrame.SetWndRect(Frect().set(x,y,x+w,y+h));
        m_activeMap->SetRounded(false);
        m_center.SetWndPos(Fvector2().set(w*.5f,h*.5f));
        if (reset && m_activeMap->BoundRect().width()>0)SetupCurrentMap();
        Frect working;
        m_clipFrame.GetAbsoluteRect(working);
        m_activeMap->WorkingArea().set(working);
        m_activeMap->SetActivePoint(command_mode::camera_position());
        float heading,pitch;
        command_mode::camera_direction().getHP(heading,pitch);
        SetHeading(-heading);
        if (!round)
        {
            const float tx=1.2f*sx,ty=1.2f*sy;
            const Frect edges[]={Frect().set(x-tx,y-ty,x+w+tx,y),Frect().set(x-tx,y+h,x+w+tx,y+h+ty),
                Frect().set(x-tx,y,x,y+h),Frect().set(x+w,y,x+w+tx,y+h)};
            for(u32 i=0;i<4;++i)
            {
                if (reset)
                {
                    m_commandEdges[i].InitTexture("ui\\gw_command\\white");
                    m_commandEdges[i].SetStretchTexture(true);
                    m_commandEdges[i].SetTextureColor(color_rgba(201,175,137,210));
                }
                m_commandEdges[i].SetWndRect(edges[i]);
            }
        }
        m_bodycamK=k;
        visible = true;
        return;
    }
    if (m_commandStyle)
    {
        visible = m_commandVisible;
        m_commandStyle = false;
        m_clipFrame.SetWndRect(m_originalRects[1]);
        m_clipFrame.SetAlignment(m_originalAlignments[1]);
        m_aureliusStyle = false;
        m_bodycamStyle = !active;
    }
    const bool aurelius = aurelius_hud_active() && !active && !humanHost;
    if (aurelius)
    {
        if (!m_aureliusStyle || !fsimilar(k,m_bodycamK))
        {
            // 2560x1440 reference transformed once into the 1024x768 UI canvas.
            constexpr float sy=768.f/1440.f;
            m_clipFrame.SetAlignment(waNone);
            m_clipFrame.SetWndRect(Frect().set(57.f*sy*k,53.f*sy,337.f*sy*k,333.f*sy));
            m_activeMap->SetRounded(false);
            const auto size=m_clipFrame.GetWndSize();
            m_center.SetWndPos(Fvector2().set(size.x*.5f,size.y*.5f));
            if(m_activeMap->BoundRect().width()>0)SetupCurrentMap();
            m_bodycamK=k;
        }
        m_aureliusStyle=true;
        return;
    }
    if (m_aureliusStyle)
    {
        // Force the existing restoration branch when another HUD is selected.
        m_aureliusStyle=false;
        m_bodycamStyle=!active;
    }
    const int layout=gw_bodycam_motion::sms_visible();
    if(active==m_bodycamStyle && (!active || (layout==m_bodycamLayout && fsimilar(k,m_bodycamK))))return;
    if(active!=m_bodycamStyle){m_lastContacts=~0u;m_blinkUntil=0;}
    m_bodycamStyle=active;m_bodycamLayout=layout;m_bodycamK=k;
    if(active)
    {
        CUIWindow* windows[]={&m_background,&m_clipFrame,&m_Counter,&m_Counter_text,&m_compass,m_clock_wnd};
        for(auto* window:windows)if(window)window->SetAlignment(waNone);
        const float w=206.f*k,h=206.f,x=12.f*k,y=gw_bodycam_motion::gps_top();
        // Load the lamp shader (shaders\r3 and shaders\gl only) only when the supported mode is active.
        m_bodycamLamp.InitTextureEx("ui\\gw_bodycam\\gps","hud\\bodycam_lamp");
        m_background.InitTexture("ui\\gw_bodycam\\gps");m_background.SetStretchTexture(true);
        m_background.SetWndRect(Frect().set(x,y,x+w,y+h));
        m_clipFrame.SetWndRect(Frect().set(x+w*.122f,y+h*.155f,x+w*.88f,y+h*.785f));
        m_compass.SetWndPos(Fvector2().set(w*.115f,h*.115f));
        const float footerTop=h*.80f,footerBottom=h*.94f;
        m_Counter.SetWndRect(Frect().set(w*.74f,footerTop,w*.88f,footerBottom));
        m_Counter_text.SetWndRect(Frect().set(0,0,w*.14f,footerBottom-footerTop));
        m_Counter_text.SetFont(UI().Font().pFontLetterica18Russian);
        m_Counter_text.SetVTextAlignment(valCenter);m_Counter_text.SetTextAlignment(CGameFont::alRight);
        m_Counter_text.SetTextColor(color_rgba(225,235,225,255));
        if(m_clock_wnd){m_clock_wnd->SetWndRect(Frect().set(w*.135f,footerTop,w*.53f,footerBottom));m_clock_wnd->SetFont(UI().Font().pFontLetterica18Russian);m_clock_wnd->SetVTextAlignment(valCenter);m_clock_wnd->SetTextAlignment(CGameFont::alLeft);m_clock_wnd->SetTextColor(color_rgba(225,235,225,255));}
        m_bodycamContacts.InitTextureEx("ui\\gw_bodycam\\gps","hud\\bodycam_lamp");
        m_bodycamContacts.SetStretchTexture(true);
        m_bodycamContacts.SetTextureColor(color_rgba(60,230,75,255));
        m_bodycamContacts.SetWndRect(Frect().set(w*.78f-3*k,h*.868f-3,w*.78f+3*k,h*.868f+3));
        m_bodycamLamp.SetWndRect(Frect().set(w*.868f-4*k,h*.077f-4,w*.868f+4*k,h*.077f+4));
    }
    else
    {
        m_background.InitTexture(m_originalTexture.c_str());m_background.SetStretchTexture(true);
        CUIWindow* windows[]={&m_background,&m_clipFrame,&m_Counter,&m_Counter_text,&m_compass,m_clock_wnd};
        for(int i=0;i<6;++i)if(windows[i]){windows[i]->SetWndRect(m_originalRects[i]);windows[i]->SetAlignment(m_originalAlignments[i]);}
        if(m_clock_wnd){m_clock_wnd->SetTextColor(m_clockColor);m_clock_wnd->SetFont(m_clockFont);m_clock_wnd->SetVTextAlignment(m_clockVAlign);m_clock_wnd->SetTextAlignment(m_clockAlign);}
        m_Counter_text.SetTextColor(m_counterColor);m_Counter_text.SetFont(m_counterFont);m_Counter_text.SetVTextAlignment(m_counterVAlign);m_Counter_text.SetTextAlignment(m_counterAlign);
    }
    m_bodycamLamp.Show(active);m_bodycamContacts.Show(active);
    m_activeMap->SetRounded(active?false:m_motionAttached);
    const Fvector2 size=m_clipFrame.GetWndSize();m_center.SetWndPos(Fvector2().set(size.x*.5f,size.y*.5f));
    if(m_activeMap->BoundRect().width()>0)SetupCurrentMap();
}
