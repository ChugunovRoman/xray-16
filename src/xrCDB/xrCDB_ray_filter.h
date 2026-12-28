#pragma once

#include "xrCDB.h"

namespace CDB
{
using ray_filter_fn = bool (*)(u32 prim_id, float range, void* ctx);

XRCDB_API void ray_query_filtered(COLLIDER& dest, u32 ray_mode, const MODEL* m_def, const Fvector& r_start,
    const Fvector& r_dir, float r_range, ray_filter_fn filter, void* ctx);
} // namespace CDB
