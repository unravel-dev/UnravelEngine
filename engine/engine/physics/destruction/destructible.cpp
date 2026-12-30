#include "destructible.h"

#include <engine/assets/impl/asset_extensions.h>

#include <box3d/types.h>
#include <uuid/generate_uuid.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace unravel
{
// Named, not anonymous: a unity build joins sources and their anonymous namespaces.
namespace destructible_detail
{
/// A mesh made from @p data, which it empties; null when @p data holds no vertices or does not load.
auto load_destructible_mesh(mesh::load_data& data, bool hardware_copy) -> std::shared_ptr<mesh>
{
    if(data.vertex_data.empty())
    {
        return nullptr;
    }
    auto made = std::make_shared<mesh>();
    const bool loaded = made->load_mesh(std::move(data), hardware_copy);
    data = {};
    return loaded ? made : nullptr;
}
} // namespace destructible_detail

void aligned_bytes::assign(const std::uint8_t* bytes, std::size_t count)
{
    resize(count);
    if(count > 0)
    {
        std::memcpy(data(), bytes, count);
    }
}

void aligned_bytes::resize(std::size_t count)
{
    blocks_.resize((count + sizeof(block) - 1) / sizeof(block));
    size_ = count;
}

auto aligned_bytes::data() -> std::uint8_t*
{
    return blocks_.empty() ? nullptr : blocks_.front().bytes;
}

auto aligned_bytes::data() const -> const std::uint8_t*
{
    return blocks_.empty() ? nullptr : blocks_.front().bytes;
}

auto aligned_bytes::size() const -> std::size_t
{
    return size_;
}

auto aligned_bytes::empty() const -> bool
{
    return size_ == 0;
}

auto get_destructible_physics_version() -> uint64_t
{
    return B3_COMPOUND_VERSION;
}

auto destructible::has_pieces() const -> bool
{
    return !pieces.empty();
}

auto destructible::get_total_volume() const -> float
{
    return std::max(report.total_volume, 1e-9f);
}

auto destructible::get_piece_size(const math::vec3& scale) const -> float
{
    // The volume at scale, not the longest side: a hit on a cube stretched into a wall reaches about a brick, not
    // a share of the wall's length.
    const float count = float(std::max<std::size_t>(pieces.size(), 1));
    const float volume_scale = std::abs(scale.x * scale.y * scale.z);
    return std::cbrt(get_total_volume() * volume_scale / count);
}

auto destructible::get_lowest_heights(const destructible_frame& frame, std::vector<float>& lowest) const -> float
{
    lowest.assign(pieces.size(), std::numeric_limits<float>::max());
    float object_lowest = std::numeric_limits<float>::max();
    for(std::size_t p = 0; p < pieces.size(); ++p)
    {
        const auto& piece = pieces[p];
        const bool has_hull = piece.hull_point_count > 0 &&
                              std::size_t(piece.first_hull_point) + piece.hull_point_count <= hull_points.size();
        if(has_hull)
        {
            for(std::uint32_t k = 0; k < piece.hull_point_count; ++k)
            {
                lowest[p] = std::min(lowest[p], frame.to_world(hull_points[piece.first_hull_point + k]).y);
            }
        }
        else
        {
            const math::bbox bounds(piece.bounds_min, piece.bounds_max);
            for(const auto& corner : bounds.get_corners())
            {
                lowest[p] = std::min(lowest[p], frame.to_world(corner).y);
            }
        }
        object_lowest = std::min(object_lowest, lowest[p]);
    }
    return object_lowest;
}

auto destructible::get_piece_bonds(std::uint32_t piece_index) const -> const std::uint32_t*
{
    return piece_bonds.data() + pieces[piece_index].first_bond;
}

auto destructible::get_piece_hull(std::uint32_t piece_index) const -> const std::uint8_t*
{
    const auto& piece = pieces[piece_index];
    if(piece.hull_size == 0 || std::size_t(piece.hull_offset) + piece.hull_size > hull_bytes.size())
    {
        return nullptr;
    }
    return hull_bytes.data() + piece.hull_offset;
}

auto destructible::get_chunk_hull(std::uint32_t chunk_index) const -> const std::uint8_t*
{
    const auto& item = chunks[chunk_index];
    if(item.hull_size == 0 || std::size_t(item.hull_offset) + item.hull_size > hull_bytes.size())
    {
        return nullptr;
    }
    return hull_bytes.data() + item.hull_offset;
}

auto destructible::prepare_pieces_mesh(bool hardware_copy) -> bool
{
    pieces_mesh = destructible_detail::load_destructible_mesh(pieces_mesh_data, hardware_copy);
    return pieces_mesh != nullptr;
}

auto destructible::prepare_gi_mesh(bool hardware_copy) -> bool
{
    gi_mesh = gi_parts.empty() ? nullptr : destructible_detail::load_destructible_mesh(gi_mesh_data, hardware_copy);
    if(!gi_mesh)
    {
        gi_parts.clear();
        gi_part_pieces.clear();
        return false;
    }
    gi_mesh_uid = generate_uuid();
    return true;
}

auto destructible::get_smallest_gi_part_count() const -> std::size_t
{
    return std::size_t(std::count_if(gi_parts.begin(),
                                     gi_parts.end(),
                                     [](const destructible_gi_part& part)
                                     {
                                         return part.first_child == UINT32_MAX;
                                     }));
}

} // namespace unravel
