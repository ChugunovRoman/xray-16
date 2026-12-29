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
#include <cstring>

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

namespace
{
// Optional UI images are single 2D textures. Check the bytes of every mip
// before handing a replacement to the renderer. Do not decode pixels here.
bool ReadThemeDDS(IReader& reader, u32& width, u32& height)
{
    u32 h[32]; // DDS magic followed by DDS_HEADER, including DDS_PIXELFORMAT
    if (reader.length() < sizeof(h))
        return false;
    reader.r(h, sizeof(h));
    if (h[0] != 0x20534444 || h[1] != 124 || h[19] != 32 || (h[28] & 0x200200) || h[6] > 1)
        return false;
    width = h[4];
    height = h[3];
    if (!width || !height || width > 16384 || height > 16384)
        return false;

    size_t bytes = sizeof(h);
    u32 block = 1, unit = 0;
    if (h[20] & 4) // FourCC
    {
        block = 4;
        switch (h[21])
        {
        case 0x31545844: // DXT1
        case 0x31495441: // ATI1
        case 0x55344342: // BC4U
        case 0x53344342: // BC4S
            unit = 8;
            break;
        case 0x32545844: // DXT2
        case 0x33545844: // DXT3
        case 0x34545844: // DXT4
        case 0x35545844: // DXT5
        case 0x32495441: // ATI2
        case 0x55354342: // BC5U
        case 0x53354342: // BC5S
            unit = 16;
            break;
        case 0x30315844: // DX10
        {
            u32 ext[5];
            bytes += sizeof(ext);
            if (reader.length() < bytes)
                return false;
            reader.r(ext, sizeof(ext));
            if (ext[1] != 3 || (ext[2] & 4) || ext[3] != 1) // 2D, no cube or array
                return false;
            const u32 format = ext[0];
            if (format == 71 || format == 72 || format == 80 || format == 81) // BC1, BC4
                unit = 8;
            else if (format == 74 || format == 75 || format == 77 || format == 78 ||
                format == 83 || format == 84 || format == 95 || format == 96 || format == 98 || format == 99)
                unit = 16; // BC2, BC3, BC5, BC6H, BC7
            else if (format == 28 || format == 29 || format == 87 || format == 88 || format == 91 || format == 93)
            {
                block = 1;
                unit = 4; // RGBA8, BGRA8, BGRX8
            }
            break;
        }
        }
    }
    else if ((h[20] & 0x40) && h[22] == 32 && h[24] == 0xff00 && (!h[26] || h[26] == 0xff000000) &&
        ((h[23] == 0xff && h[25] == 0xff0000) || (h[23] == 0xff0000 && h[25] == 0xff)))
        unit = 4;
    else if (h[22] == 8 && (((h[20] & 2) && h[26] == 0xff) || ((h[20] & 0x20000) && h[23] == 0xff)))
        unit = 1;
    if (!unit)
        return false;

    u32 w = width, hgt = height;
    for (u32 levels = h[7] ? h[7] : 1; levels; --levels)
    {
        bytes += ((w + block - 1) / block) * ((hgt + block - 1) / block) * unit;
        if (bytes > reader.length() || (levels > 1 && w == 1 && hgt == 1))
            return false;
        w = w > 1 ? w / 2 : 1;
        hgt = hgt > 1 ? hgt / 2 : 1;
    }
    return true;
}

// Keep the last DDS header only for the duration of a probe. No shader creation,
// fallback texture, or stale negative cache after the atlas registry is rebuilt.
struct ThemeTextureProbe
{
    shared_str file;
    u32 width = 0, height = 0;
    xr_string error;

    bool CheckFile(pcstr path)
    {
        if (!path || !*path || *path == '/' || *path == '\\' || std::strlen(path) >= 200 ||
            std::strchr(path, ':') || std::strstr(path, ".."))
            return false;
        if (file == path)
            return true;
        string_path fullPath;
        if (!FS.exist(fullPath, "$game_textures$", path, ".dds"))
            return false;
        IReader* reader = FS.r_open(fullPath);
        if (!reader)
            return false;
        const bool valid = ReadThemeDDS(*reader, width, height);
        FS.r_close(reader);
        if (!valid)
            return false;
        file = path;
        return true;
    }

    bool Part(const xr_string& id, Frect& rect, bool allowRaw = false)
    {
        TEX_INFO info;
        if (!CUITextureMaster::FindItem(id.c_str(), info))
        {
            if (allowRaw && CheckFile(id.c_str()))
                return true;
            error = "missing texture or invalid DDS: " + id;
            return false;
        }
        rect = info.rect;
        if (CheckFile(info.file.c_str()) && rect.x1 >= 0 && rect.y1 >= 0 &&
            rect.width() >= 1.f && rect.height() >= 1.f && rect.x2 <= width && rect.y2 <= height)
            return true;
        error = "invalid atlas file or rectangle: " + id;
        return false;
    }

    bool Line(const xr_string& id, bool vertical, Frect* parts)
    {
        if (!Part(id + "_b", parts[0]) || !Part(id + "_back", parts[1]) || !Part(id + "_e", parts[2]))
            return false;
        for (int i = 1; i < 3; ++i)
        {
            if (vertical ? !fsimilar(parts[0].width(), parts[i].width()) :
                           !fsimilar(parts[0].height(), parts[i].height()))
                return false;
        }
        return true;
    }

    bool Frame(const xr_string& id)
    {
        // CUIFrameWindow uses one shader for all nine rectangles.
        Frect r[9];
        constexpr pcstr suffix[] = { "_lt", "_t", "_rt", "_l", "_back", "_r", "_lb", "_b", "_rb" };
        for (int i = 0; i < 9; ++i)
        {
            const shared_str previous = file;
            if (!Part(id + suffix[i], r[i]))
                return false;
            if (i && previous != file)
            {
                error = "frame parts must share one atlas";
                return false;
            }
        }
        return fsimilar(r[0].height(), r[1].height()) && fsimilar(r[0].height(), r[2].height()) &&
            fsimilar(r[3].height(), r[5].height()) && fsimilar(r[6].height(), r[7].height()) &&
            fsimilar(r[6].height(), r[8].height()) && fsimilar(r[0].width(), r[3].width()) &&
            fsimilar(r[0].width(), r[6].width()) && fsimilar(r[1].width(), r[7].width()) &&
            fsimilar(r[2].width(), r[5].width()) && fsimilar(r[2].width(), r[8].width());
    }

    bool Check(const xr_string& id, const xr_string& kind)
    {
        Frect normal[3];
        if (kind == "image")
            return Part(id, normal[0], true);
        if (kind == "frame")
            return Frame(id);
        if (kind == "frame_line" || kind == "frame_line_vertical")
            return Line(id, kind == "frame_line_vertical", normal);

        const bool line = kind == "button_line" || kind == "button_line_vertical";
        if (!line && kind != "button")
            return false;
        const bool vertical = kind == "button_line_vertical";
        if (line ? !Line(id + "_e", vertical, normal) : !Part(id + "_e", normal[0]))
            return false;
        for (pcstr state : { "_d", "_t", "_h" })
        {
            Frect next[3];
            if (line ? !Line(id + state, vertical, next) : !Part(id + state, next[0]))
                return false;
            for (int i = 0; i < (line ? 3 : 1); ++i)
                if (!fsimilar(normal[i].width(), next[i].width()) || !fsimilar(normal[i].height(), next[i].height()))
                    return false;
        }
        return true;
    }
};

xr_set<xr_string> warnedThemeTextures;
} // namespace

bool CUITextureMaster::CanUseTexture(pcstr name, pcstr kind, bool report)
{
    if (!kind)
        return false;
    if (!name || !*name || std::strlen(name) >= 200)
    {
        if (report && warnedThemeTextures.emplace(xr_string(kind) + ":").second)
            Msg("~ [ui.theme] %s: invalid texture name", kind);
        return false;
    }

    ThemeTextureProbe probe;
    if (probe.Check(name, kind))
        return true;
    if (report && warnedThemeTextures.emplace(xr_string(kind) + ":" + name).second)
        Msg("~ [ui.theme] %s '%s': %s", kind, name,
            probe.error.empty() ? "incompatible part dimensions" : probe.error.c_str());
    return false;
}

void CUITextureMaster::FreeTexInfo()
{
    warnedThemeTextures.clear();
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
    // Callers get this as is when nothing is found, and Frect has no default values.
    TEX_INFO info;
    info.rect.set_zero();

    // Keep the lookup outside of VERIFY: it is empty in release.
    [[maybe_unused]] const bool found = FindItem(texture_name, default_texture, info);
    VERIFY4(found, "Can't find texture", texture_name.c_str(), default_texture);

    return info;
}

bool CUITextureMaster::FindItem(const shared_str& texture_name, TEX_INFO& outValue)
{
    return FindItem(texture_name, nullptr, outValue);
}

bool CUITextureMaster::FindItem(const shared_str& texture_name, pcstr default_texture, TEX_INFO& outValue)
{
    // Both names can be null, and a string can't be made from a null pointer.
    for (pcstr name : { texture_name.c_str(), default_texture })
    {
        if (!name)
            continue;

        const auto it = m_textures.find(name);
        if (it != m_textures.end())
        {
            outValue = it->second;
            return true;
        }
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
