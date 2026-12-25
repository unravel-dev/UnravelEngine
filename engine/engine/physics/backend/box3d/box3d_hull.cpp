#include "box3d_hull.h"

#include <box3d/constants.h>

#include <algorithm>

namespace box3d
{
namespace
{
/// The most vertices a hull may keep and still fit Box3D's limits whatever its shape: a hull of V vertices made of
/// triangles has 3V - 6 edges and 2V - 4 faces, and Box3D takes at most B3_MAX_HULL_EDGES edges and
/// B3_MAX_HULL_FACES faces.
constexpr int hull_vertices_within_limits = (B3_MAX_HULL_EDGES + 6) / 3;
static_assert(2 * hull_vertices_within_limits - 4 <= B3_MAX_HULL_FACES, "a hull within the edge limit fits the faces");
/// Fewer vertices than Box3D's most, tried before hull_vertices_within_limits: most detailed meshes fit with these.
constexpr int hull_vertices_reduced = 64;

/// Box3D finds a hull too thin under a thousandth of its longest side, and under its slop (5 mm) at any size. From this
/// longest side on, the first of the two decides.
const float hull_judged_by_shape = 1000.0f * B3_LINEAR_SLOP;
/// The most a small hull is enlarged to be made: Box3D scales it back by no less than its least scale.
constexpr float hull_most_enlarged = 1.0f / B3_MIN_SCALE;

/// The bit the piece of a destructible's surface id starts at, above the combine modes.
constexpr std::uint64_t destructible_piece_shift = 32;

/// Set while a hull is tried with more vertices than Box3D's limits may allow.
thread_local int hull_attempts_in_progress = 0;

/// The hull of @p points with as many vertices as Box3D takes for its shape. Null for one Box3D finds too thin.
auto create_hull_of_most_vertices(const b3Vec3* points, int count) -> b3HullData*
{
    for(const int max_vertices : {int(B3_MAX_HULL_VERTICES), hull_vertices_reduced})
    {
        ++hull_attempts_in_progress;
        b3HullData* hull = b3CreateHull(points, count, max_vertices);
        --hull_attempts_in_progress;
        if(hull != nullptr)
        {
            return hull;
        }
    }
    return b3CreateHull(points, count, hull_vertices_within_limits);
}

/// The hull of @p points made @p enlarged times as large and brought back to their size.
auto create_enlarged_hull(const b3Vec3* points, int count, float enlarged) -> b3HullData*
{
    std::vector<b3Vec3> enlarged_points(points, points + count);
    for(b3Vec3& point : enlarged_points)
    {
        point = b3MulSV(enlarged, point);
    }
    b3HullData* enlarged_hull = create_hull_of_most_vertices(enlarged_points.data(), count);
    if(enlarged_hull == nullptr)
    {
        return nullptr;
    }
    const float back = 1.0f / enlarged;
    b3HullData* hull = b3CloneAndTransformHull(enlarged_hull, b3Transform_identity, {back, back, back});
    b3DestroyHull(enlarged_hull);
    return hull;
}
} // namespace

auto create_hull_within_limits(const b3Vec3* points, int count) -> b3HullData*
{
    if(count <= 0)
    {
        return nullptr;
    }
    const b3Vec3 size = b3MulSV(2.0f, b3AABB_Extents(b3MakeAABB(points, count, 0.0f)));
    const float longest_side = std::max({size.x, size.y, size.z});
    const bool is_small = longest_side > 0.0f && longest_side < hull_judged_by_shape;
    const bool is_under_slop = std::min({size.x, size.y, size.z}) < B3_LINEAR_SLOP;
    b3HullData* hull = is_small && is_under_slop ? nullptr : create_hull_of_most_vertices(points, count);
    if(hull == nullptr && is_small)
    {
        // A coin, a pane of glass, a model in small units: enlarged, its shape decides and not its size.
        hull = create_enlarged_hull(points, count, std::min(hull_judged_by_shape / longest_side, hull_most_enlarged));
    }
    return hull;
}

auto is_trying_hull_within_limits() -> bool
{
    return hull_attempts_in_progress > 0;
}

auto encode_destructible_piece(std::uint64_t material_id, std::uint32_t piece) -> std::uint64_t
{
    const std::uint64_t low_bits = material_id & ((std::uint64_t(1) << destructible_piece_shift) - 1u);
    return low_bits | ((std::uint64_t(piece) + 1u) << destructible_piece_shift);
}

auto decode_destructible_piece(std::uint64_t material_id) -> int
{
    const std::uint64_t stored = material_id >> destructible_piece_shift;
    return stored == 0 ? -1 : static_cast<int>(stored - 1u);
}

auto make_piece_compound_bytes(const b3HullData* const* hulls, std::uint32_t count, b3Vec3 scale)
    -> std::vector<std::uint8_t>
{
    const bool is_unit_scale = scale.x == 1.0f && scale.y == 1.0f && scale.z == 1.0f;
    std::vector<b3HullData*> scaled_hulls;
    std::vector<b3CompoundHullDef> children;
    children.reserve(count);
    for(std::uint32_t piece = 0; piece < count; ++piece)
    {
        const b3HullData* hull = hulls[piece];
        if(hull != nullptr && !is_unit_scale)
        {
            b3HullData* scaled = b3CloneAndTransformHull(hull, b3Transform_identity, scale);
            if(scaled != nullptr)
            {
                scaled_hulls.push_back(scaled);
            }
            hull = scaled;
        }
        if(hull == nullptr)
        {
            continue;
        }
        b3CompoundHullDef child{};
        child.hull = hull;
        child.transform = b3Transform_identity;
        child.material = b3DefaultSurfaceMaterial();
        child.material.userMaterialId = encode_destructible_piece(0, piece);
        children.push_back(child);
    }
    std::vector<std::uint8_t> bytes;
    if(!children.empty())
    {
        b3CompoundDef def{};
        def.hulls = children.data();
        def.hullCount = static_cast<int>(children.size());
        if(b3CompoundData* compound = b3CreateCompound(&def))
        {
            const auto* data = reinterpret_cast<const std::uint8_t*>(compound);
            bytes.assign(data, data + compound->byteCount);
            b3DestroyCompound(compound);
        }
    }
    for(b3HullData* hull : scaled_hulls)
    {
        b3DestroyHull(hull);
    }
    return bytes;
}

auto find_compound_piece_hulls(const std::uint8_t* bytes, std::size_t size, std::uint32_t piece_count)
    -> std::vector<const b3HullData*>
{
    std::vector<const b3HullData*> hulls;
    const b3CompoundData* compound = b3ValidateCompound(bytes, static_cast<int>(size));
    if(compound == nullptr || compound->hullOffset <= 0)
    {
        return hulls;
    }
    const b3SurfaceMaterial* materials = b3GetCompoundMaterials(compound);
    if(materials == nullptr)
    {
        return hulls;
    }
    hulls.assign(piece_count, nullptr);
    for(int i = 0; i < compound->hullCount; ++i)
    {
        const b3CompoundHull child = b3GetCompoundHull(compound, i);
        if(child.materialIndex < 0 || child.materialIndex >= compound->materialCount)
        {
            continue;
        }
        const int piece = decode_destructible_piece(materials[child.materialIndex].userMaterialId);
        if(piece >= 0 && static_cast<std::uint32_t>(piece) < piece_count)
        {
            hulls[piece] = child.hull;
        }
    }
    return hulls;
}

} // namespace box3d
