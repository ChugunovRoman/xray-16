// file:		UITextureMaster.h
// description:	holds info about shared textures. able to initialize external controls
//				through IUITextureControl interface
// created:		11.05.2005
// author:		Serge Vynnychenko
// mail:		narrator@gsc-game.kiev.ua
//
// copyright 2005 GSC Game World

#include "pch.hpp"
#include "UITextureMaster.h"
#include "xrEngine/device.h"
#include "xrUICore/XML/xrUIXmlParser.h"
#include "Static/UIStaticItem.h"
#include "uiabstract.h"
#include "xrUIXmlParser.h"
#include "Include/xrRender/UIShader.h"
#include "xrCore/Threading/Lock.hpp"
#include "xrCore/Threading/ScopeLock.hpp"
#include "xrCore/ContentPatches.h"
#include <iostream>

xr_map<xr_string, TEX_INFO> CUITextureMaster::m_textures;
xr_map<sh_pair, ui_shader> CUITextureMaster::m_shaders;

namespace
{
// Direct DDS files have no atlas rectangle. Share only the default HUD shader.
xr_map<shared_str, ui_shader> hudShaders;

bool HudLoading()
{
    // Client sync builds the UI before the load screen is registered.
    return !g_loading_events.empty() || load_screen_renderer.IsActive();
}

// id -> the owner of the file that gave it (ParseShTexInfo with an owner: ui\textures_descr\ by UICore)
xr_map<xr_string, xr_string> ui_texture_descr_owners;

void UITextureDescrOwner(const xr_string& id, pcstr owner)
{
    if (!owner)
    {
        ui_texture_descr_owners.erase(id); // given by a file of no known owner (texture_desc, a script) now
        return;
    }
    xr_string& previous = ui_texture_descr_owners[id];
    if (!previous.empty() && previous != owner)
    {
        using namespace xray::content_patches;
        constexpr pcstr file = "ui\\textures_descr";
        RecordAtom(AtomKind::Texture, file, id.c_str(), previous.c_str());
        xr_string previous_owner;
        if (RecordAtom(AtomKind::Texture, file, id.c_str(), owner, &previous_owner))
        {
            Msg("~ [addon:%s] ui texture [%s] is given by addon '%s' too - '%s' wins (the order of the addons), "
                "console dltx_conflicts", owner, id.c_str(), previous_owner.c_str(), owner);
        }
    }
    previous = owner;
}
} // namespace

void CUITextureMaster::FreeTexInfo()
{
    m_textures.clear();
    ui_texture_descr_owners.clear();
    hudShaders.clear();
    FreeCachedShaders();
}

void CUITextureMaster::FreeCachedShaders()
{
    m_shaders.clear();
    // The periodic purge can run during precache or while waiting for input.
    // FreeTexInfo still releases everything unconditionally on a UI reset.
    if (!hudShaders.empty() && !HudLoading())
        hudShaders.clear();
}
void CUITextureMaster::ParseShTexInfo(pcstr path, pcstr xml_file, pcstr owner)
{
    CUIXml xml;
    xml.Load(CONFIG_PATH, path, xml_file);

    ParseShTexInfo(xml, true, owner);
}

void CUITextureMaster::ParseShTexInfo(pcstr xml_file)
{
    CUIXml xml;
    if (!xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, xml_file, false))
        return;
    const shared_str file = xml.Read("file_name", 0, "");

    const int num = xml.GetNodesNum("", 0, "texture");
    for (int i = 0; i < num; i++)
    {
        TEX_INFO info;

        info.file = file;

        info.rect.x1 = xml.ReadAttribFlt("texture", i, "x");
        info.rect.x2 = xml.ReadAttribFlt("texture", i, "width") + info.rect.x1;
        info.rect.y1 = xml.ReadAttribFlt("texture", i, "y");
        info.rect.y2 = xml.ReadAttribFlt("texture", i, "height") + info.rect.y1;
        xr_string id = xml.ReadAttrib("texture", i, "id");

        if (m_textures.find(id) == m_textures.end())
            m_textures.emplace(id, info);
        else
            m_textures[id] = info;
        UITextureDescrOwner(id, nullptr);
    }
}

void CUITextureMaster::ParseShTexInfo(CUIXml& xml, bool override, pcstr owner)
{
    const int files_num = xml.GetNodesNum("", 0, "file");

    for (int fi = 0; fi < files_num; ++fi)
    {
        XML_NODE root_node = xml.GetLocalRoot();
        shared_str file = xml.ReadAttrib("file", fi, "name");

        XML_NODE node = xml.NavigateToNode("file", fi);

        const int num = xml.GetNodesNum(node, "texture");
        for (int i = 0; i < num; i++)
        {
            TEX_INFO info;

            info.file = file;

            info.rect.x1 = xml.ReadAttribFlt(node, "texture", i, "x");
            info.rect.x2 = xml.ReadAttribFlt(node, "texture", i, "width") + info.rect.x1;
            info.rect.y1 = xml.ReadAttribFlt(node, "texture", i, "y");
            info.rect.y2 = xml.ReadAttribFlt(node, "texture", i, "height") + info.rect.y1;
            xr_string id = xml.ReadAttrib(node, "texture", i, "id");

            if (m_textures.find(id) == m_textures.end())
            {
                m_textures.emplace(id, info);
                UITextureDescrOwner(id, owner);
            }
            else if (override)
            {
                m_textures[id] = info;
                UITextureDescrOwner(id, owner);
            }
        }

        xml.SetLocalRoot(root_node);
    }
}

bool CUITextureMaster::IsSh(const shared_str& texture_name)
{
    return strchr(texture_name.c_str(), _DELIMITER) == nullptr;
}

bool CUITextureMaster::InitTexture(
    const shared_str& texture_name, const shared_str& shader_name, ui_shader& out_shader, Frect& out_rect)
{
    xr_string key{texture_name.c_str()};
    xr_map<xr_string, TEX_INFO>::iterator it = m_textures.find(key);
    if (it != m_textures.end())
    {
        sh_pair p = {it->second.file, shader_name};
        xr_map<sh_pair, ui_shader>::iterator sh_it = m_shaders.find(p);
        if (sh_it == m_shaders.end())
            m_shaders[p]->create(shader_name.c_str(), it->second.file.c_str());

        out_shader = m_shaders[p];
        out_rect = (*it).second.rect;
        return true;
    }

    out_shader->create(shader_name.c_str(), texture_name.c_str());
    return false;
}

bool CUITextureMaster::InitTexture(const shared_str& texture_name, CUIStaticItem* tc, const shared_str& shader_name)
{
    xr_string key{texture_name.c_str()};
    xr_map<xr_string, TEX_INFO>::iterator it = m_textures.find(key);
    if (it != m_textures.end())
    {
        sh_pair p = {it->second.file, shader_name};
        xr_map<sh_pair, ui_shader>::iterator sh_it = m_shaders.find(p);
        if (sh_it == m_shaders.end())
            m_shaders[p]->create(shader_name.c_str(), it->second.file.c_str());

        tc->SetShader(m_shaders[p]);
        tc->SetTextureRect((*it).second.rect);
        tc->SetSize(Fvector2().set(it->second.rect.width(), it->second.rect.height()));
        return true;
    }

    constexpr char prefix[] = "ui\\gw_aurelius\\";
    const bool hud = !strncmp(texture_name.c_str(), prefix, sizeof(prefix) - 1) &&
        shader_name.c_str() && !strcmp(shader_name.c_str(), "hud" DELIMITER "default");
    if (hud)
    {
        const auto entry = hudShaders.find(texture_name);
        if (entry != hudShaders.end())
        {
            // Match CreateShader: invalidate both the old size and the UV rectangle.
            tc->SetShader(entry->second);
            tc->uFlags.set(CUIStaticItem::flValidSize, FALSE);
            return false;
        }
    }

    tc->CreateShader(texture_name.c_str(), shader_name.c_str());
    if (hud && HudLoading() && tc->GetShader()->inited())
        hudShaders.emplace(texture_name, tc->GetShader());
    return false;
}

Frect CUITextureMaster::GetTextureRect(const shared_str& texture_name)
{
    TEX_INFO info = FindItem(texture_name);
    return info.rect;
}

pcstr CUITextureMaster::GetTextureFileName(pcstr texture_name)
{
    TEX_INFO info = FindItem(texture_name);
    return info.file.c_str();
}

float CUITextureMaster::GetTextureHeight(const shared_str& texture_name)
{
    TEX_INFO info = FindItem(texture_name);
    return info.rect.height();
}

float CUITextureMaster::GetTextureWidth(const shared_str& texture_name)
{
    TEX_INFO info = FindItem(texture_name);
    return info.rect.width();
}

bool CUITextureMaster::GetTextureHeight(const shared_str& texture_name, float& outValue)
{
    TEX_INFO info;
    if (FindItem(texture_name, info))
    {
        outValue = info.rect.height();
        return true;
    }
    return false;
}

bool CUITextureMaster::GetTextureWidth(const shared_str& texture_name, float& outValue)
{
    TEX_INFO info;
    if (FindItem(texture_name, info))
    {
        outValue = info.rect.width();
        return true;
    }
    return false;

}

TEX_INFO CUITextureMaster::FindItem(const shared_str& texture_name, pcstr default_texture /*= nullptr*/)
{
    TEX_INFO info;

    VERIFY4(FindItem(texture_name, default_texture, info),
        "Can't find texture", texture_name.c_str(), default_texture);

    return info;
}

bool CUITextureMaster::FindItem(const shared_str& texture_name, TEX_INFO& outValue)
{
    return FindItem(texture_name, nullptr, outValue);
}

bool CUITextureMaster::FindItem(const shared_str& texture_name, pcstr default_texture, TEX_INFO& outValue)
{
    xr_string key{texture_name.c_str()};
    auto it = m_textures.find(key);

    if (it != m_textures.end())
    {
        outValue = it->second;
        return true;
    }

    it = m_textures.find(default_texture);
    if (it != m_textures.end())
    {
        outValue = it->second;
        return true;
    }

    return false;
}

bool CUITextureMaster::ItemExist(const shared_str& texture_name)
{
    xr_string key{texture_name.c_str()};
    const auto it = m_textures.find(key);
    return it != m_textures.end();
}

void CUITextureMaster::GetTextureShader(const shared_str& texture_name, ui_shader& sh)
{
    xr_string key{texture_name.c_str()};
    const auto it = m_textures.find(key);
    R_ASSERT3(it != m_textures.end(), "can't find texture", texture_name.c_str());

    sh->create("hud\\default", it->second.file.c_str());
}
