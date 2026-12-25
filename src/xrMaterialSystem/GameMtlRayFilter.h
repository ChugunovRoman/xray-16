#pragma once

#include <cstdint>

namespace game_mtl_ray
{
// Must match SGameMtl::flPassable / SGameMtl::flLiquid in GameMtlLib.h and EPS in math_constants.h.
constexpr std::uint32_t kFlagPassable = 1u << 7u;
constexpr std::uint32_t kFlagLiquid = 1u << 9u;
constexpr float kEps = 0.0000100f;

// True for surfaces that bullets pass straight through without stopping (reeds/bushes, wire fence, water, fake).
// Mirrors level_script.cpp ray_pick_solid (!flPassable && fShootFactor > EPS) and CBulletManager::ObjectHit
// (fsimilar(fShootFactor, 0.f)). Used by CAI_Stalker firing/FF ray checks (never grants vision spotting).
constexpr bool is_bullet_passable(std::uint32_t mtl_flags, float shoot_factor) noexcept
{
    return (mtl_flags & kFlagPassable) != 0u || shoot_factor <= kEps;
}

// True for passable, non-liquid, bullet-passable, semi-transparent foliage (materials\bush, materials\bush_sux).
// Level CFORM compiles foliage as single-sided triangles even though the renderer draws them two-sided; testing
// only these materials two-sided in vision queries eliminates one-way mirror sightlines without changing solid
// geometry culling or weakening stealth concealment.
constexpr bool is_two_sided_foliage(
    std::uint32_t mtl_flags, float shoot_factor, float vis_transparency) noexcept
{
    return (mtl_flags & kFlagPassable) != 0u &&
        (mtl_flags & kFlagLiquid) == 0u &&
        shoot_factor <= kEps &&
        vis_transparency > kEps &&
        vis_transparency < (1.f - kEps);
}

// Exact Moller-Trumbore front-face determinant sign matching xrCDB_ray.cpp ray_collider::_tri() with OPT_CULL
// (edge1 = p1 - p0, edge2 = p2 - p0, pvec = dir x edge2, det = edge1 . pvec; front-facing iff det >= EPS).
template <typename Vec3>
inline bool is_tri_front_facing(const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& dir) noexcept
{
    const float e1x = p1.x - p0.x;
    const float e1y = p1.y - p0.y;
    const float e1z = p1.z - p0.z;
    const float e2x = p2.x - p0.x;
    const float e2y = p2.y - p0.y;
    const float e2z = p2.z - p0.z;
    const float px = dir.y * e2z - dir.z * e2y;
    const float py = dir.z * e2x - dir.x * e2z;
    const float pz = dir.x * e2y - dir.y * e2x;
    const float det = e1x * px + e1y * py + e1z * pz;
    return det >= kEps;
}

struct StaticVisionHitResult
{
    bool applied{false};
    bool hit_opaque{false};
    bool stop_ray{false};
};

// Evaluates a single static triangle hit during a vision ray (VisionBatch, Feel::Vision, ray_vision_transparency).
// Non-foliage back-faces are skipped to preserve exact CDB::OPT_CULL behavior on solid geometry; passable foliage
// (bush / bush_sux) attenuates visibility from both sides so single-sided reed curtains cannot act as one-way mirrors.
template <typename Vec3>
inline StaticVisionHitResult apply_static_vision_hit(const Vec3& p0, const Vec3& p1, const Vec3& p2,
    const Vec3& ray_dir, std::uint32_t mtl_flags, float shoot_factor, float vis_transparency,
    float& accumulated_vis) noexcept
{
    StaticVisionHitResult res{};
    const bool two_sided = is_two_sided_foliage(mtl_flags, shoot_factor, vis_transparency);
    if (!two_sided && !is_tri_front_facing(p0, p1, p2, ray_dir))
        return res;

    res.applied = true;
    accumulated_vis *= vis_transparency;
    if (vis_transparency <= kEps)
    {
        accumulated_vis = 0.f;
        res.hit_opaque = true;
        res.stop_ray = true;
    }
    else if (accumulated_vis <= kEps)
    {
        accumulated_vis = 0.f;
        res.stop_ray = true;
    }
    return res;
}
} // namespace game_mtl_ray
