#include "pch_script.h"
#include "VisionBatch.h"
#include "CustomMonster.h"

#include "xrCDB/xr_area.h"
#include "xrCDB/xrCDB.h"
#include "xrEngine/IGame_Level.h"
#include "xrMaterialSystem/GameMtlLib.h"

#include "xrCore/Threading/ParallelFor.hpp"
#include "xrCore/Threading/TaskManager.hpp"

#include "performance_cvars.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

VisionBatch g_vision_batch;

void VisionBatch::Reset()
{
    m_rays.clear();
    m_entries.clear();
    m_current_npc = nullptr;
}

u32 VisionBatch::BeginEntry(CCustomMonster* npc)
{
    m_current_npc = npc;
    VisionBatchEntry e;
    e.npc = npc;
    e.first_ray = static_cast<u32>(m_rays.size());
    e.ray_count = 0;
    m_entries.push_back(e);
    return static_cast<u32>(m_entries.size() - 1);
}

u32 VisionBatch::AddRay(const Fvector& start, const Fvector& dir, float range)
{
    VisionBatchRay r;
    r.start = start;
    r.dir = dir;
    r.range = range;
    r.accumulated_vis = 1.f;
    r.static_hit_opaque = false;
    r.blocking_verts[0].set(0, 0, 0);
    r.blocking_verts[1].set(0, 0, 0);
    r.blocking_verts[2].set(0, 0, 0);
    r.blocking_element = -1;
    m_rays.push_back(r);
    return static_cast<u32>(m_rays.size() - 1);
}

void VisionBatch::EndEntry()
{
    if (m_entries.empty())
        return;
    VisionBatchEntry& e = m_entries.back();
    e.ray_count = static_cast<u32>(m_rays.size()) - e.first_ray;
    if (e.ray_count == 0)
        m_entries.pop_back(); // NPC had no rays — remove entry
    m_current_npc = nullptr;
}

void VisionBatch::AbortEntry()
{
    if (m_entries.empty())
        return;
    VisionBatchEntry& e = m_entries.back();
    m_rays.resize(e.first_ray); // discard rays
    m_entries.pop_back();
    m_current_npc = nullptr;
}

namespace
{

struct VisionTrace
{
    VisionBatchRay& ray;
    const CDB::MODEL& model;
};

bool vision_hit(void* context, u32 id, float)
{
    auto& trace = *static_cast<VisionTrace*>(context);
    const CDB::TRI& tri = trace.model.get_tris()[id];
    const float transparency = GMLib.GetMaterialByIdx(tri.material)->fVisTransparencyFactor;
    trace.ray.accumulated_vis *= transparency;

    // Stop only on the same material as the old loop, never on a small accumulated product.
    if (!fis_zero(transparency))
        return true;

    trace.ray.static_hit_opaque = true;
    trace.ray.blocking_element = static_cast<int>(id);
    const Fvector* verts = trace.model.get_verts();
    for (u32 i = 0; i < 3; ++i)
        trace.ray.blocking_verts[i].set(verts[tri.verts[i]]);
    return false;
}

void execute_one_ray(VisionBatchRay& ray, const CDB::MODEL& model)
{
    VisionTrace trace{ ray, model };
    ray.accumulated_vis = 1.f;
    CDB::detail::visit_ray_culled(model, ray.start, ray.dir, ray.range, vision_hit, &trace);
}

} // namespace

void VisionBatch::ExecuteParallel()
{
    if (m_rays.empty())
        return;

    const CDB::MODEL& model = *g_pGameLevel->ObjectSpace.GetStaticModel();
    if (TaskScheduler && static_cast<int>(m_rays.size()) >= npc_perf_vision_parallel_batch_min_rays)
    {
        PERF_INC(vision_parallel);
        xr_parallel_for(TaskRange(size_t(0), m_rays.size()),
            [this, &model](const TaskRange<size_t>& range) {
                for (size_t i = range.begin(); i != range.end(); ++i)
                    execute_one_ray(m_rays[i], model);
            });
    }
    else
    {
        PERF_INC(vision_serial);
        for (size_t i = 0; i < m_rays.size(); ++i)
            execute_one_ray(m_rays[i], model);
    }
}
