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

#include <deque>

VisionBatch g_vision_batch;

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
namespace
{
struct RayChunk
{
    u32 first;
    xr_vector<VisionBatchRay> rays;
    Task* task;
    bool remote, compatible;
};

// Only the batch owner appends entries. The deque keeps addresses stable while workers trace copies.
std::deque<RayChunk> chunks;

void launch_rays(const VisionBatchEntry& entry, const VisionBatchRay* rays);
void finish_rays(VisionBatchRay* rays, size_t count, const CDB::MODEL& model);
} // namespace
#endif

void VisionBatch::Reset()
{
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    for (auto& chunk : chunks)
        TaskScheduler->Wait(*chunk.task);
    std::atomic_thread_fence(std::memory_order_acquire);
    chunks.clear();
#endif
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
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    else
        launch_rays(e, m_rays.data());
#endif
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

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
void launch_rays(const VisionBatchEntry& entry, const VisionBatchRay* rays)
{
    static const bool enabled = strstr(Core.Params, "-nonrt_verify") || strstr(Core.Params, "-nonrt_batch") ||
        (!strstr(Core.Params, "-no_pseq_defaults") && !strstr(Core.Params, "-no_nonrt_batch"));
    if (!enabled || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount() ||
        xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Game)
        return;

    auto& chunk = chunks.emplace_back();
    chunk.first = entry.first_ray;
    chunk.rays.assign(rays + entry.first_ray, rays + entry.first_ray + entry.ray_count);
    const auto* model = g_pGameLevel->ObjectSpace.GetStaticModel();
    const auto caller = std::this_thread::get_id();
    const auto fp = _mm_getcsr() & 0xffc0u;
    chunk.task = &TaskScheduler->AddTask([&chunk, model, caller, fp] {
        ZoneScopedN("NonRT/VisionRays");
        chunk.remote = std::this_thread::get_id() != caller;
        chunk.compatible = (_mm_getcsr() & 0xffc0u) == fp;
        if (chunk.compatible)
            for (auto& ray : chunk.rays)
                execute_one_ray(ray, *model);
    });
}

void finish_rays(VisionBatchRay* rays, size_t count, const CDB::MODEL& model)
{
    static const bool verify = strstr(Core.Params, "-nonrt_verify") != nullptr;
    static u32 batches, jobs, remote, early, checked, applied, fallback;
    for (const auto& chunk : chunks)
        if (chunk.task->IsFinished())
        {
            std::atomic_thread_fence(std::memory_order_acquire);
            early += chunk.remote;
        }

    size_t cursor = 0;
    for (auto& chunk : chunks)
    {
        TaskScheduler->Wait(*chunk.task);
        std::atomic_thread_fence(std::memory_order_acquire);
        ++jobs;
        remote += chunk.remote;
        while (cursor < chunk.first)
            execute_one_ray(rays[cursor++], model);
        for (const auto& result : chunk.rays)
        {
            auto& target = rays[cursor++];
            if (!chunk.compatible)
            {
                ++fallback;
                execute_one_ray(target, model);
            }
            else if (verify)
            {
                ++checked;
                execute_one_ray(target, model);
                if (memcmp(&target.accumulated_vis, &result.accumulated_vis, sizeof(float)) ||
                    target.static_hit_opaque != result.static_hit_opaque ||
                    target.blocking_element != result.blocking_element ||
                    memcmp(target.blocking_verts, result.blocking_verts, sizeof(target.blocking_verts)))
                    Msg("! [nonrt_rays] mismatch");
            }
            else
            {
                ++applied;
                target = result;
            }
        }
    }
    while (cursor < count)
        execute_one_ray(rays[cursor++], model);
    chunks.clear();
    if (++batches % 64 == 0)
    {
        static const bool report = strstr(Core.Params, "-nonrt_verify") || strstr(Core.Params, "-nonrt_batch") ||
            strstr(Core.Params, "-pseq_stats");
        if (report)
            Msg("* [nonrt_rays] jobs=%u remote=%u early=%u checked=%u applied=%u fallback=%u",
                jobs, remote, early, checked, applied, fallback);
        jobs = remote = early = checked = applied = fallback = 0;
    }
}
#endif
} // namespace

void VisionBatch::ExecuteParallel()
{
    if (m_rays.empty())
        return;

    const CDB::MODEL& model = *g_pGameLevel->ObjectSpace.GetStaticModel();
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (!chunks.empty())
    {
        PERF_INC(vision_parallel);
        finish_rays(m_rays.data(), m_rays.size(), model);
        return;
    }
#endif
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
