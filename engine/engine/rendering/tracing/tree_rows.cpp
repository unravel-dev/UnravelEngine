#include "tree_rows.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{
namespace
{

/// The last step of a node's grid.
constexpr uint32_t last_grid_step = 255;

/// A node's grid along one axis.
class grid_axis
{
public:
    /// Over what lies from @p low to @p high; over anything where nothing does.
    grid_axis(float low, float high)
    {
        if(!(low <= high))
        {
            return;
        }
        corner_ = low;
        // A flat node has a grid too, so that a lane without a child is one the ray misses.
        step_ = std::max(float((double(high) - double(low)) / last_grid_step), std::numeric_limits<float>::min());
        while(get_side(last_grid_step) < double(high))
        {
            step_ = std::nextafter(step_, std::numeric_limits<float>::max());
        }
        steps_per_unit_ = 1.0 / double(step_);
    }

    auto get_corner() const -> float
    {
        return corner_;
    }

    auto get_step() const -> float
    {
        return step_;
    }

    /// A step of the grid at or below @p side: the last such, or by rounding the one before.
    auto get_step_below(float side) const -> uint32_t
    {
        uint32_t steps = get_whole_steps(side);
        while(steps > 0 && get_side(steps) > double(side))
        {
            --steps;
        }
        return steps;
    }

    /// The first step of the grid at or above @p side, or by rounding the one after.
    auto get_step_above(float side) const -> uint32_t
    {
        uint32_t steps = get_whole_steps(side);
        while(steps < last_grid_step && get_side(steps) < double(side))
        {
            ++steps;
        }
        return steps;
    }

private:
    auto get_side(uint32_t steps) const -> double
    {
        return double(corner_) + double(step_) * steps;
    }

    auto get_whole_steps(float side) const -> uint32_t
    {
        return uint32_t(std::clamp((double(side) - double(corner_)) * steps_per_unit_, 0.0, double(last_grid_step)));
    }

    float corner_ = 0.0f;
    float step_ = 1.0f;
    double steps_per_unit_ = 1.0;
};

/// The low and the high sides of a node's children along one axis in steps of its grid, a byte a lane.
struct packed_sides
{
    uint32_t low = 0;
    uint32_t high = 0;
};

/// Packs the sides @p low and @p high of @p children, four words; a lane without a child gets sides that hold nothing.
auto pack_sides(const math::vec4& low,
                const math::vec4& high,
                const uint32_t* children,
                const grid_axis& axis) -> packed_sides
{
    packed_sides sides;
    for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
    {
        const bool has_child = children[lane] != raytracing::gpu_tree::empty_child;
        sides.low |= (has_child ? axis.get_step_below(low[int(lane)]) : last_grid_step) << (lane * 8);
        sides.high |= (has_child ? axis.get_step_above(high[int(lane)]) : 0u) << (lane * 8);
    }
    return sides;
}

auto pack_node(const raytracing::gpu_tree& tree, size_t index) -> packed_node
{
    using raytracing::gpu_tree;
    const math::vec4* rows = tree.node_bounds.data() + index * gpu_tree::bounds_rows;
    const uint32_t* children = tree.node_children.data() + index * gpu_tree::lanes;
    const math::bbox bounds = tree.get_node_bounds(index);
    const grid_axis x(bounds.min.x, bounds.max.x);
    const grid_axis y(bounds.min.y, bounds.max.y);
    const grid_axis z(bounds.min.z, bounds.max.z);
    const packed_sides sides_x = pack_sides(rows[0], rows[1], children, x);
    const packed_sides sides_y = pack_sides(rows[2], rows[3], children, y);
    const packed_sides sides_z = pack_sides(rows[4], rows[5], children, z);
    packed_node node{{x.get_corner(), y.get_corner(), z.get_corner()},
                     x.get_step(),
                     {sides_x.low, sides_x.high, sides_y.low, sides_y.high},
                     {sides_z.low, sides_z.high},
                     y.get_step(),
                     z.get_step(),
                     {}};
    // A lane without a child stands for the first one, which a ray let into it by rounding then only meets twice. A node
    // without any keeps gpu_tree::empty_child.
    const uint32_t empty_child = gpu_tree::empty_child;
    std::replace_copy(children, children + gpu_tree::lanes, node.children, empty_child, children[0]);
    return node;
}

} // namespace

void write_tree_nodes(hpp::span<triangle_row> rows, size_t first_row, const raytracing::gpu_tree& tree)
{
    for(size_t node = 0; node < tree.node_children.size() / raytracing::gpu_tree::lanes; ++node)
    {
        const packed_node packed = pack_node(tree, node);
        copy_row_words(rows, first_row + node * triangle_rows::node, &packed, sizeof(packed) / sizeof(uint32_t));
    }
}

void write_tree_blocks(hpp::span<triangle_row> rows, size_t first_row, const raytracing::gpu_tree& tree)
{
    constexpr size_t corner_rows = raytracing::gpu_tree::corner_rows;
    for(size_t block = 0; block < tree.block_triangles.size() / words_per_triangle_row; ++block)
    {
        const size_t row = first_row + block * triangle_rows::block;
        copy_row_words(rows,
                       row,
                       tree.block_corners.data() + block * corner_rows,
                       corner_rows * words_per_triangle_row);
        copy_row_words(rows,
                       row + corner_rows,
                       tree.block_triangles.data() + block * words_per_triangle_row,
                       words_per_triangle_row);
    }
}

} // namespace unravel
