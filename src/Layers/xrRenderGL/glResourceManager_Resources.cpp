#include "stdafx.h"
#pragma hdrstop

#include "xrCore/Threading/ScopeLock.hpp"

#include "../xrRender/ResourceManager.h"
#include "../xrRender/tss.h"
#include "../xrRender/Blender.h"
#include "../xrRender/Blender_Recorder.h"
#include "Layers/xrRender/BufferUtils.h"
#include "Layers/xrRender/ShaderResourceTraits.h"
#include "Layers/xrRenderGL/glSvpWorkerObjects.hpp" // R16 stage 2d: the worker needs the pass's stage programs

namespace xray::render::RENDER_NAMESPACE
{
//--------------------------------------------------------------------------------------------------------------
SPass* CResourceManager::_CreatePass(const SPass& proto)
{
    // 40-parallel-prefetch.md (plans/optimization_mt): through the hash index, it was a walk over v_passes
    ScopeLock scope(&m_create_lock);
    const size_t hash = proto.hash();
    if (SPass* pass = m_passes_index.find(hash, [&](const SPass& registered) { return registered.equal(proto); }))
        return pass;

    SPass* P = v_passes.emplace_back(xr_new<SPass>());
    m_passes_index.insert(hash, P); // the fields below are those of proto: the same hash
    P->dwFlags |= xr_resource_flagged::RF_REGISTERED;
    P->state = proto.state;
    P->ps = proto.ps;
    P->vs = proto.vs;
    P->gs = proto.gs;
    P->pp = proto.pp;
    P->constants = proto.constants;
    P->T = proto.T;
#ifdef _EDITOR
    P->M = proto.M;
#endif
    P->C = proto.C;
    P->inst = proto.inst; // GPU instancing: the INSTANCED twin (plans/render_instancing/plan.md)

    return P;
}

//--------------------------------------------------------------------------------------------------------------

SDeclaration* CResourceManager::_CreateDecl(const D3DVERTEXELEMENT9* dcl)
{
    // Search equal code
    for (SDeclaration* D : v_declarations)
    {
        if (!D->dcl_code.empty() && dcl_equal(dcl, &D->dcl_code.front()))
            return D;
    }

    SDeclaration* D = v_declarations.emplace_back(xr_new<SDeclaration>());
    glGenVertexArrays(1, &D->dcl);

    u32 dcl_size = GetDeclLength(dcl) + 1;
    D->dcl_code.assign(dcl, dcl + dcl_size);
    ConvertVertexDeclaration(dcl, D);
    D->dwFlags |= xr_resource_flagged::RF_REGISTERED;

    return D;
}

//--------------------------------------------------------------------------------------------------------------

SPP* CResourceManager::_CreatePP(pcstr vs, pcstr ps, pcstr gs, pcstr hs, pcstr ds)
{
    pcstr skinning{}, samples{};
    switch (RImplementation.shader_skinning()) // 40-parallel-prefetch.md: per thread
    {
    case -1: skinning = "";   break;
    case  0: skinning = "_0"; break;
    case  1: skinning = "_1"; break;
    case  2: skinning = "_2"; break;
    case  3: skinning = "_3"; break;
    case  4: skinning = "_4"; break;
    default: NODEFAULT;
    }
    switch (RImplementation.m_MSAASample)
    {
    case -1: samples = "";   break;
    case  0: samples = "_0"; break;
    case  1: samples = "_1"; break;
    case  2: samples = "_2"; break;
    case  3: samples = "_3"; break;
    case  4: samples = "_4"; break;
    case  5: samples = "_5"; break;
    case  6: samples = "_6"; break;
    case  7: samples = "_7"; break;
    default: NODEFAULT;
    }

    // GPU instancing (plans/render_instancing/plan.md): the program of the INSTANCED vertex shader is another one
    const pcstr instanced = RImplementation.shader_instanced() ? "_i" : "";

    string256 name{};
    strconcat(name, vs, skinning, instanced, "|", ps, samples, "|", gs/*, "|", hs, "|", ds*/); // XXX: Tesselation

    const auto iterator = m_pp.find(name);

    if (iterator != m_pp.end())
        return iterator->second;

    SPP* pp = xr_new<SPP>();

    pp->dwFlags |= xr_resource_flagged::RF_REGISTERED;
    m_pp.emplace(pp->set_name(name), pp);

    return pp;
}

bool CResourceManager::_LinkPP(SPass& pass)
{
    auto& pp = *pass.pp;
    if (pp.pp)
        return true;

    if (GLAD_GL_ARB_separate_shader_objects)
    {
        pp.pp = GLGeneratePipeline(pp.cName.c_str(), pass.ps->sh, pass.vs->sh, pass.gs ? pass.gs->sh : 0);
        // R16 stage 2d (glSvpWorkerObjects.hpp): a program pipeline is a container object, i.e. one per GL context, so
        // the scope worker cannot bind this one. It builds its own from the same stage programs - remember which ones.
        if (pp.pp)
            SvpWorkerObjectsRegisterPass(pp.pp, pass.vs ? pass.vs->sh : 0, pass.ps ? pass.ps->sh : 0,
                pass.gs ? pass.gs->sh : 0);
    }
    else
    {
        pp.pp = GLLinkMonolithicProgram(pp.cName.c_str(), pass.ps->sh, pass.vs->sh, pass.gs->sh);
        pp.constants.parse(&pp.pp, RC_dest_all);

        pass.ps = nullptr;
        pass.vs = nullptr;
        pass.gs = nullptr;
    }

    return pp.pp != 0;
}

void CResourceManager::_DeletePP(const SPP* pp)
{
    SvpWorkerObjectsForgetPass(pp->pp);
    if (0 == (pp->dwFlags & xr_resource_flagged::RF_REGISTERED))
        return;

    const pstr N = const_cast<pstr>(pp->cName.c_str());
    auto iterator = m_pp.find(N);

    if (iterator != m_pp.end())
    {
        m_pp.erase(iterator);
        return;
    }

#ifndef MASTER_GOLD
    Msg("! ERROR: Failed to find program pipeline '%s'", pp->cName.c_str());
#endif
}

//--------------------------------------------------------------------------------------------------------------

SVS* CResourceManager::_CreateVS(cpcstr shader, u32 flags /*= 0*/)
{
    string_path name;
    xr_strcpy(name, shader);
    switch (RImplementation.shader_skinning()) // 40-parallel-prefetch.md: per thread
    {
    case 0:
        xr_strcat(name, "_0");
        break;
    case 1:
        xr_strcat(name, "_1");
        break;
    case 2:
        xr_strcat(name, "_2");
        break;
    case 3:
        xr_strcat(name, "_3");
        break;
    case 4:
        xr_strcat(name, "_4");
        break;
    }
    // GPU instancing (plans/render_instancing/plan.md): the INSTANCED variant is another shader, another cache file
    if (RImplementation.shader_instanced())
        xr_strcat(name, "_i");

    return CreateShader<SVS>(name, shader, flags);
}

void CResourceManager::_DeleteVS(const SVS* vs)
{
    if (!vs)
        return;
    DestroyShader(vs);
}

//--------------------------------------------------------------------------------------------------------------
SPS* CResourceManager::_CreatePS(LPCSTR _name)
{
    string_path name;
    xr_strcpy(name, _name);
    switch (RImplementation.m_MSAASample)
    {
    case 0:
        xr_strcat(name, "_0");
        break;
    case 1:
        xr_strcat(name, "_1");
        break;
    case 2:
        xr_strcat(name, "_2");
        break;
    case 3:
        xr_strcat(name, "_3");
        break;
    case 4:
        xr_strcat(name, "_4");
        break;
    case 5:
        xr_strcat(name, "_5");
        break;
    case 6:
        xr_strcat(name, "_6");
        break;
    case 7:
        xr_strcat(name, "_7");
        break;
    }

    return CreateShader<SPS>(name, _name);
}

void CResourceManager::_DeletePS(const SPS* ps) { DestroyShader(ps); }

//--------------------------------------------------------------------------------------------------------------
SGS* CResourceManager::_CreateGS(LPCSTR Name) { return CreateShader<SGS>(Name); }
void CResourceManager::_DeleteGS(const SGS* gs) { DestroyShader(gs); }

SHS* CResourceManager::_CreateHS(LPCSTR Name) { return CreateShader<SHS>(Name); }
void CResourceManager::_DeleteHS(const SHS* HS) { DestroyShader(HS); }

SDS* CResourceManager::_CreateDS(LPCSTR Name) { return CreateShader<SDS>(Name); }
void CResourceManager::_DeleteDS(const SDS* DS) { DestroyShader(DS); }

SCS* CResourceManager::_CreateCS(LPCSTR Name) { return CreateShader<SCS>(Name); }
void CResourceManager::_DeleteCS(const SCS* CS) { DestroyShader(CS); }

//--------------------------------------------------------------------------------------------------------------
} // namespace xray::render::RENDER_NAMESPACE
