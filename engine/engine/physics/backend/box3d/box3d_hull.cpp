#include "box3d_hull.h"

#include <box3d/constants.h>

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

/// The bit the piece of a destructible's surface id starts at, above the combine modes.
constexpr std::uint64_t destructible_piece_shift = 32;

/// Set while a hull is tried with more vertices than Box3D's limits may allow.
thread_local int hull_attempts_in_progress = 0;
} // namespace

auto create_hull_within_limits(const b3Vec3* points, int count) -> b3HullData*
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
            const int byte_count = compound->byteCount;
            const std::uint8_t* data = b3ConvertCompoundToBytes(compound);
            bytes.assign(data, data + byte_count);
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
    if(bytes == nullptr || size < sizeof(b3CompoundData))
    {
        return hulls;
    }
    const auto* compound = reinterpret_cast<const b3CompoundData*>(bytes);
    if(compound->version != B3_COMPOUND_VERSION || compound->byteCount != static_cast<int>(size) ||
       compound->hullOffset <= 0)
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
