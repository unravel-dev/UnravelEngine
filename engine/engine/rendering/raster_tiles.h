#pragma once

#include <engine/engine_export.h>

#include <bgfx/bgfx.h>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <array>
#include <bit>
#include <cstdint>

namespace unravel
{

/// A rectangle of a render target, in the uv that it is read with.
struct raster_rect
{
    math::vec2 min{0.0f};
    math::vec2 max{1.0f};
};

/// Where a render target drawn without perspective shows a position.
struct ENGINE_EXPORT raster_placement
{
    /// The uv of an offset from @ref origin: along each axis, its product with the offset and 1.
    std::array<math::vec4, 2> uv_rows{};
    math::vec3 origin{0.0f};
    /// How much wider than what it is asked for a rectangle is on each side.
    float margin = 0.0f;

    /// @param uv_from_offset Takes offsets from @p origin to the uv of the target, bx layout (a point p maps to p * M).
    static auto make(const float (&uv_from_offset)[16], const math::vec3& origin, float margin) -> raster_placement;

    /// The rectangle that @p world_bounds covers.
    auto get_rect(const math::bbox& world_bounds) const -> raster_rect;
    auto get_rect(const math::bsphere& world_bounds) const -> raster_rect;
    /// That of a box at the offset @p center, whose sides lie @p half_edges from there.
    auto get_rect(const math::vec3& center, const std::array<math::vec3, 3>& half_edges) const -> raster_rect;
};

/**
 * @brief A part of a render target: tiles of a grid that lies over it.
 */
class ENGINE_EXPORT raster_tiles
{
public:
    /// The tiles along a side of the target.
    static constexpr std::uint32_t side = 16;

    /// The tiles from the first column and row on to before the last.
    struct extent
    {
        std::uint32_t first_column = 0;
        std::uint32_t first_row = 0;
        std::uint32_t end_column = 0;
        std::uint32_t end_row = 0;
    };

    /// Adds the tiles that @p rect covers some of.
    void add(const raster_rect& rect);
    /// Whether @p rect covers some of one of the tiles.
    auto touches(const raster_rect& rect) const -> bool;

    auto is_empty() const -> bool;
    /// Whether it is the whole target.
    auto is_full() const -> bool;
    /// How much of the target it is, 1 for all of it.
    auto get_share() const -> float;

    /// The smallest block of tiles around all of them, which are not none.
    auto get_extent() const -> extent;

    /// Calls @p visit with the first row and the number of rows of each block of rows that have tiles: (row, count).
    template<typename Visitor>
    void for_each_band(Visitor&& visit) const
    {
        for(std::uint32_t row = 0; row < side; ++row)
        {
            const std::uint32_t first = row;
            while(row < side && rows_[row] != 0)
            {
                ++row;
            }
            if(row > first)
            {
                visit(first, row - first);
            }
        }
    }

    /// Calls @p visit with the first tile of each row of tiles without a gap, and with how many they are: (column, row, count).
    template<typename Visitor>
    void for_each_run(Visitor&& visit) const
    {
        for(std::uint32_t row = 0; row < side; ++row)
        {
            std::uint32_t left = rows_[row];
            while(left != 0)
            {
                const auto column = std::uint32_t(std::countr_zero(left));
                const auto count = std::uint32_t(std::countr_one(left >> column));
                visit(column, row, count);
                left &= ~(((1u << count) - 1u) << column);
            }
        }
    }

    /// A bit a column for each row from the top, the first column lowest.
    auto get_rows() const -> const std::array<std::uint16_t, side>&
    {
        return rows_;
    }

private:
    std::array<std::uint16_t, side> rows_{};
};

/// A part of a render target that is drawn without perspective.
struct raster_part
{
    raster_placement placement;
    raster_tiles tiles;

    /// Whether any of @p bounds, which raster_placement::get_rect takes, lies in it.
    template<typename... Bounds>
    auto touches(const Bounds&... bounds) const -> bool
    {
        return tiles.touches(placement.get_rect(bounds...));
    }
};

/// The vertices of triangles that cover @p tiles, which are not none, at the depth @p depth, as gfx::clip_quad covers a whole
/// target. They last for the frame; none when it has no room for them.
ENGINE_EXPORT auto make_tile_quads(const raster_tiles& tiles, float depth) -> hpp::optional<bgfx::TransientVertexBuffer>;

} // namespace unravel
