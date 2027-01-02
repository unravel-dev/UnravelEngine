#include "raster_tiles.h"

#include <graphics/vertex_decl.h>

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace
{

/// The tiles that a rectangle covers some of along one side of the target: from the first on to before the last. None where it
/// lies beside that.
struct tile_span
{
    std::uint32_t first = 0;
    std::uint32_t end = 0;
};

auto get_tile_span(float min, float max) -> tile_span
{
    constexpr auto side = float(raster_tiles::side);
    // Written so that what is no number covers the whole side.
    const float first = min * side > 0.0f ? std::min(std::floor(min * side), side) : 0.0f;
    const float end = max * side < side ? std::max(std::floor(max * side) + 1.0f, 0.0f) : side;
    return {std::uint32_t(first), std::uint32_t(end)};
}

/// A bit for each of the columns of @p span.
auto get_column_bits(const tile_span& span) -> std::uint16_t
{
    return span.first < span.end ? std::uint16_t(((1u << (span.end - span.first)) - 1u) << span.first) : std::uint16_t(0);
}

/// The rectangle around the offset @p center, where @p get_reach tells how far from there it goes along a row.
template<typename Reach>
auto make_rect(const raster_placement& placement, const math::vec3& center, Reach&& get_reach) -> raster_rect
{
    raster_rect rect;
    for(int axis = 0; axis < 2; ++axis)
    {
        const math::vec3 row(placement.uv_rows[size_t(axis)]);
        const float middle = math::dot(row, center) + placement.uv_rows[size_t(axis)].w;
        const float reach = get_reach(row) + placement.margin;
        rect.min[axis] = middle - reach;
        rect.max[axis] = middle + reach;
    }
    return rect;
}

} // namespace

auto raster_placement::make(const float (&uv_from_offset)[16], const math::vec3& origin, float margin) -> raster_placement
{
    const math::mat4 rows = math::transpose(math::make_mat4(uv_from_offset));
    return {{rows[0], rows[1]}, origin, margin};
}

auto raster_placement::get_rect(const math::bbox& world_bounds) const -> raster_rect
{
    const math::vec3 half = world_bounds.get_extents();
    return make_rect(*this,
                     world_bounds.get_center() - origin,
                     [&](const math::vec3& row)
                     {
                         return math::dot(math::abs(row), half);
                     });
}

auto raster_placement::get_rect(const math::bsphere& world_bounds) const -> raster_rect
{
    return make_rect(*this,
                     world_bounds.position - origin,
                     [&](const math::vec3& row)
                     {
                         return math::length(row) * world_bounds.radius;
                     });
}

auto raster_placement::get_rect(const math::vec3& center, const std::array<math::vec3, 3>& half_edges) const -> raster_rect
{
    return make_rect(*this,
                     center,
                     [&](const math::vec3& row)
                     {
                         return math::abs(math::dot(row, half_edges[0])) + math::abs(math::dot(row, half_edges[1])) +
                                math::abs(math::dot(row, half_edges[2]));
                     });
}

void raster_tiles::add(const raster_rect& rect)
{
    const std::uint16_t columns = get_column_bits(get_tile_span(rect.min.x, rect.max.x));
    const tile_span rows = get_tile_span(rect.min.y, rect.max.y);
    for(std::uint32_t row = rows.first; row < rows.end; ++row)
    {
        rows_[row] |= columns;
    }
}

auto raster_tiles::touches(const raster_rect& rect) const -> bool
{
    const std::uint16_t columns = get_column_bits(get_tile_span(rect.min.x, rect.max.x));
    const tile_span rows = get_tile_span(rect.min.y, rect.max.y);
    std::uint32_t touched = 0;
    for(std::uint32_t row = rows.first; row < rows.end; ++row)
    {
        touched |= std::uint32_t(rows_[row] & columns);
    }
    return touched != 0;
}

auto raster_tiles::is_empty() const -> bool
{
    return std::all_of(rows_.begin(), rows_.end(), [](std::uint16_t row) { return row == 0; });
}

auto raster_tiles::is_full() const -> bool
{
    return std::all_of(rows_.begin(), rows_.end(), [](std::uint16_t row) { return row == 0xffff; });
}

auto raster_tiles::get_share() const -> float
{
    std::uint32_t count = 0;
    for_each_run([&](std::uint32_t, std::uint32_t, std::uint32_t run) { count += run; });
    return float(count) / float(side * side);
}

auto raster_tiles::get_extent() const -> extent
{
    extent result{side, side, 0, 0};
    std::uint32_t columns = 0;
    for(std::uint32_t row = 0; row < side; ++row)
    {
        if(rows_[row] != 0)
        {
            columns |= rows_[row];
            result.first_row = std::min(result.first_row, row);
            result.end_row = row + 1;
        }
    }
    result.first_column = std::uint32_t(std::countr_zero(columns));
    result.end_column = std::uint32_t(std::bit_width(columns));
    return result;
}

auto make_tile_quads(const raster_tiles& tiles, float depth) -> hpp::optional<bgfx::TransientVertexBuffer>
{
    std::uint32_t run_count = 0;
    tiles.for_each_run([&](std::uint32_t, std::uint32_t, std::uint32_t) { ++run_count; });
    const std::uint32_t vertex_count = 6 * run_count;
    const auto& layout = gfx::pos_texcoord0_vertex::get_layout();
    if(bgfx::getAvailTransientVertexBuffer(vertex_count, layout) != vertex_count)
    {
        return hpp::nullopt;
    }
    bgfx::TransientVertexBuffer vb;
    bgfx::allocTransientVertexBuffer(&vb, vertex_count, layout);
    auto* vertex = reinterpret_cast<gfx::pos_texcoord0_vertex*>(vb.data);
    tiles.for_each_run(
        [&](std::uint32_t column, std::uint32_t row, std::uint32_t count)
        {
            constexpr std::uint32_t corners[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
            for(const auto& corner : corners)
            {
                vertex->u = float(column + corner[0] * count) / float(raster_tiles::side);
                vertex->v = float(row + corner[1]) / float(raster_tiles::side);
                vertex->x = vertex->u * 2.0f - 1.0f;
                vertex->y = 1.0f - vertex->v * 2.0f;
                vertex->z = depth;
                ++vertex;
            }
        });
    return vb;
}

} // namespace unravel
