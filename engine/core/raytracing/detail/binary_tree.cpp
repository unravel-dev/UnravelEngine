#include "binary_tree.h"

#include "binned_split.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>

namespace raytracing::detail
{
namespace
{
/// Bins per axis an object split sorts centroids into, and a spatial split cuts a node into. A node of few references
/// takes fewer for its object split, a base and a share of its count: most would only be swept empty.
constexpr uint32_t k_object_bins = 32;
constexpr uint32_t k_object_bins_base = 8;
constexpr uint32_t k_references_per_object_bin = 4;
constexpr uint32_t k_spatial_bins = 16;
/// Spatial splits may add this share of the triangles again as extra references.
constexpr float k_spatial_split_budget = 0.5f;
/// A spatial split is searched only where the best object split's two boxes overlap by this share of the root's
/// surface, and taken only where it costs less than this share of the object split.
constexpr float k_spatial_overlap_threshold = 0.001f;
constexpr float k_spatial_cost_threshold = 0.99f;
/// From this share of the root's surface on, the search cuts the triangles at every plane between two bins. Below it,
/// where most nodes are and little is to be gained, it goes by their boxes and cuts them only at the best plane.
constexpr float k_exact_overlap_threshold = 0.01f;
/// How much dearer than the object split the best plane may look by the boxes alone and still be tried.
constexpr float k_box_estimate_slack = 1.3f;
/// A clipped box grows by this many float steps of its coordinates, so the rounding of a clip never leaves part of a
/// triangle outside the boxes of its references.
constexpr float k_clip_padding_steps = 4.0f;
/// Up to this depth the build splits by the surface area heuristic, below it at the centroid median: the median halves
/// every range, and no range of 32-bit indices can be halved more often than this leaves room for.
constexpr uint32_t k_max_heuristic_depth = k_max_tree_depth - 32;

/// A triangle, or the part of one a spatial split left on one side of its plane, as the build sees it: its box, and in
/// the w lane of the minimum the triangle's index.
struct reference
{
    /// What the index's bits are raised by: read as a float they are then a number of ordinary size, as a processor may
    /// take a hundred times as long over arithmetic on a denormal one, even in a lane nobody reads.
    static constexpr uint32_t k_triangle_offset = 0x20000000u;

    math::vec4 min;
    math::vec4 max;

    auto get_triangle() const -> uint32_t
    {
        uint32_t triangle = 0;
        std::memcpy(&triangle, reinterpret_cast<const std::byte*>(&min) + 3 * sizeof(float), sizeof(triangle));
        return triangle - k_triangle_offset;
    }

    void set_triangle(uint32_t triangle)
    {
        const uint32_t bits = triangle + k_triangle_offset;
        std::memcpy(reinterpret_cast<std::byte*>(&min) + 3 * sizeof(float), &bits, sizeof(bits));
    }

    /// Twice the box's centre.
    auto get_center() const -> math::vec4
    {
        return min + max;
    }
};

/// The references of a node to be: some of a buffer, within the room they and their parts may take there.
struct reference_range
{
    ///< The boxes of the references and of their centres (reference::get_center).
    lane_bounds bounds;
    lane_bounds centers;
    ///< Which of the two buffers holds them.
    uint32_t buffer = 0;
    uint32_t begin = 0;
    uint32_t count = 0;
    ///< The room, the same in both buffers. What the references leave of it is what spatial splits may still add.
    uint32_t room_begin = 0;
    uint32_t room_end = 0;
    uint32_t depth = 0;
    ///< The node this range is the right child of; the left child and the root have none to tell.
    uint32_t parent = 0;

    auto get_budget() const -> uint32_t
    {
        return room_end - room_begin - count;
    }
};

/// The cheapest split found for a node: an object split by centroid bin, or a spatial split at a plane.
struct split_choice
{
    float cost = std::numeric_limits<float>::max();
    uint32_t axis = 0;
    ///< Bins left of the split, of @ref bins.
    uint32_t position = 0;
    uint32_t bins = 0;
    bool is_spatial = false;
    ///< How many references a spatial split adds: those across its plane.
    uint32_t added = 0;
    ///< How much of an object split's two boxes overlaps, which decides whether a spatial split is worth a look.
    float overlap = 0.0f;

    auto is_valid() const -> bool
    {
        return cost < std::numeric_limits<float>::max();
    }
};

/// What a side of @p triangles in @p bounds costs a ray that enters the node.
auto get_side_cost(const lane_bounds& bounds, uint32_t triangles) -> float
{
    return float(get_block_count(triangles)) * bounds.get_surface();
}

/// Half the surface of what @p a and @p b share.
auto get_overlap(const lane_bounds& a, const lane_bounds& b) -> float
{
    lane_bounds shared;
    shared.min = math::max(a.min, b.min);
    shared.max = math::min(a.max, b.max);
    const std::array<float, 4> size = math::get_lanes(shared.max - shared.min);
    return size[0] >= 0.0f && size[1] >= 0.0f && size[2] >= 0.0f ? shared.get_surface() : 0.0f;
}

class binary_tree_builder
{
public:
    binary_tree_builder(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& indices)
        : positions_(positions)
        , indices_(indices)
    {
    }

    auto build() -> binary_tree
    {
        binary_tree tree;
        reference_range root = gather_references();
        if(root.count == 0)
        {
            return tree;
        }
        root_surface_ = root.bounds.get_surface();
        tree.nodes.reserve(root.room_end);
        tree.triangles.reserve(root.room_end);
        // One right child per level.
        std::array<reference_range, k_max_tree_depth + 1> waiting;
        uint32_t waiting_count = 0;
        reference_range current = root;
        while(true)
        {
            const uint32_t index = uint32_t(tree.nodes.size());
            binary_node& node = tree.nodes.emplace_back();
            node.bounds = current.bounds;
            node.first = uint32_t(tree.triangles.size());
            if(current.parent != k_no_parent)
            {
                tree.nodes[current.parent].right = index;
            }
            if(current.count > k_block_triangles)
            {
                reference_range right;
                split(current, right);
                right.parent = index;
                waiting[waiting_count++] = right;
                continue;
            }
            node.count = current.count;
            const reference* references = buffers_[current.buffer].get() + current.begin;
            for(uint32_t i = 0; i < current.count; ++i)
            {
                tree.triangles.push_back(references[i].get_triangle());
            }
            if(waiting_count == 0)
            {
                break;
            }
            current = waiting[--waiting_count];
        }
        // The counts of the nodes above the leaves, whose children all come later.
        for(size_t i = tree.nodes.size(); i-- > 0;)
        {
            binary_node& node = tree.nodes[i];
            if(!node.is_leaf())
            {
                node.count = tree.nodes[i + 1].count + tree.nodes[node.right].count;
            }
        }
        return tree;
    }

private:
    static constexpr uint32_t k_no_parent = std::numeric_limits<uint32_t>::max();

    auto get_corner(uint32_t triangle, uint32_t corner) const -> math::vec4
    {
        return math::vec4(positions_[indices_[size_t(triangle) * 3 + corner]], 0.0f);
    }

    /// One reference per triangle whose corners are finite, with room for the parts spatial splits add.
    auto gather_references() -> reference_range
    {
        const uint32_t triangle_count = uint32_t(indices_.size() / 3);
        // Not std::make_unique, which would clear them.
        const size_t room = triangle_count + size_t(k_spatial_split_budget * float(triangle_count));
        buffers_[0].reset(new reference[room]);
        buffers_[1].reset(new reference[room]);
        reference* references = buffers_[0].get();
        reference_range root;
        for(uint32_t triangle = 0; triangle < triangle_count; ++triangle)
        {
            const math::vec4 a = get_corner(triangle, 0);
            const math::vec4 b = get_corner(triangle, 1);
            const math::vec4 c = get_corner(triangle, 2);
            reference item;
            item.min = math::min(a, math::min(b, c));
            item.max = math::max(a, math::max(b, c));
            // Zero times a coordinate is zero unless it is infinite or not a number, and the sum keeps either.
            const math::vec4 check = a * 0.0f + b * 0.0f + c * 0.0f;
            if(!(check.x + check.y + check.z == 0.0f))
            {
                continue;
            }
            root.bounds.grow(item.min);
            root.bounds.grow(item.max);
            root.centers.grow(item.get_center());
            item.set_triangle(triangle);
            references[root.count++] = item;
        }
        root.room_end = root.count + uint32_t(k_spatial_split_budget * float(root.count));
        root.parent = k_no_parent;
        return root;
    }

    /// Splits @p range: it becomes the left part, @p right the right one.
    void split(reference_range& range, reference_range& right)
    {
        reference_range left;
        if(range.depth < k_max_heuristic_depth)
        {
            const split_choice choice = choose_split(range);
            if(choice.is_valid())
            {
                if(choice.is_spatial)
                {
                    partition_at_plane(range, choice, left, right);
                }
                else
                {
                    partition_by_center(range, choice, left, right);
                }
            }
        }
        if(left.count == 0 || right.count == 0)
        {
            partition_at_median(range, left, right);
        }
        left.depth = range.depth + 1;
        right.depth = range.depth + 1;
        left.parent = k_no_parent;
        range = left;
    }

    auto choose_split(const reference_range& range) const -> split_choice
    {
        const split_choice object = find_object_split(range);
        const bool overlaps = object.overlap >= k_spatial_overlap_threshold * root_surface_;
        if(!object.is_valid() || !overlaps || range.get_budget() == 0)
        {
            return object;
        }
        const float limit = k_spatial_cost_threshold * object.cost;
        split_choice spatial;
        if(object.overlap >= k_exact_overlap_threshold * root_surface_)
        {
            spatial = find_spatial_split(range);
        }
        else
        {
            spatial = find_box_split(range);
            if(!(spatial.cost < k_box_estimate_slack * object.cost) || spatial.added > range.get_budget())
            {
                return object;
            }
            spatial.cost = get_plane_cost(range, spatial);
        }
        return spatial.cost < limit && spatial.added <= range.get_budget() ? spatial : object;
    }

    /// The cheapest object split: centroids binned along each axis, the plane between two bins.
    auto find_object_split(const reference_range& range) const -> split_choice
    {
        const uint32_t bin_count =
            std::min(k_object_bins, k_object_bins_base + range.count / k_references_per_object_bin);
        axis_bins<k_object_bins> bins(bin_count);
        const bin_grid grid(range.centers, bin_count);
        const reference* references = buffers_[range.buffer].get() + range.begin;
        for(const reference* item = references; item != references + range.count; ++item)
        {
            const std::array<float, 4> index = grid.get_bins(item->get_center());
            for(uint32_t axis = 0; axis < 3; ++axis)
            {
                bin& target = bins[axis][uint32_t(index[axis])];
                target.bounds.grow(item->min, item->max);
                ++target.enter;
            }
        }
        const auto get_cost = [](const lane_bounds& bounds, uint32_t count, uint32_t)
        {
            return get_side_cost(bounds, count);
        };
        split_choice best;
        best.bins = bin_count;
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            const auto take = [&](uint32_t position, uint32_t)
            {
                best.axis = axis;
                best.position = position;
            };
            sweep_bins<&bin::enter, k_object_bins>(
                bins[axis], bins[axis], bin_count, best.cost, get_cost, get_cost, take);
        }
        best.overlap = get_overlap(bins.get_bounds(best.axis, 0, best.position),
                                   bins.get_bounds(best.axis, best.position, bin_count));
        return best;
    }

    /**
     * @brief The cheapest spatial split: the node cut into equal bins along each axis, every reference clipped into
     *        the bins it spans, the plane between two bins.
     */
    auto find_spatial_split(const reference_range& range) const -> split_choice
    {
        axis_bins<k_spatial_bins> bins(k_spatial_bins);
        const bin_grid grid(range.bounds, k_spatial_bins);
        const reference* references = buffers_[range.buffer].get() + range.begin;
        for(const reference* item = references; item != references + range.count; ++item)
        {
            const std::array<float, 4> first = grid.get_bins(item->min);
            const std::array<float, 4> last = grid.get_bins(item->max);
            for(uint32_t axis = 0; axis < 3; ++axis)
            {
                const uint32_t first_bin = uint32_t(first[axis]);
                const uint32_t last_bin = uint32_t(last[axis]);
                ++bins[axis][first_bin].enter;
                ++bins[axis][last_bin].exit;
                if(first_bin == last_bin)
                {
                    bins[axis][first_bin].bounds.grow(item->min, item->max);
                    continue;
                }
                clip_into_bins(*item, axis, grid, first_bin, last_bin, bins[axis]);
            }
        }
        const auto get_cost = [](const lane_bounds& bounds, uint32_t count, uint32_t, uint32_t)
        {
            return get_side_cost(bounds, count);
        };
        return find_plane(range, bins, bins, get_cost, get_cost);
    }

    /// The cheapest plane between two bins of any axis for a spatial split of @p range. The costs of its sides are
    /// asked for by the side's bounds, its count, the bin after the plane and the axis.
    template<typename GetLeftCost, typename GetRightCost>
    static auto find_plane(const reference_range& range,
                           const axis_bins<k_spatial_bins>& entering,
                           const axis_bins<k_spatial_bins>& leaving,
                           const GetLeftCost& get_left_cost,
                           const GetRightCost& get_right_cost) -> split_choice
    {
        split_choice best;
        best.bins = k_spatial_bins;
        best.is_spatial = true;
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            sweep_bins<&bin::exit, k_spatial_bins>(
                entering[axis],
                leaving[axis],
                k_spatial_bins,
                best.cost,
                [&](const lane_bounds& bounds, uint32_t count, uint32_t split)
                {
                    return get_left_cost(bounds, count, split, axis);
                },
                [&](const lane_bounds& bounds, uint32_t count, uint32_t split)
                {
                    return get_right_cost(bounds, count, split, axis);
                },
                [&](uint32_t position, uint32_t parts)
                {
                    best.axis = axis;
                    best.position = position;
                    best.added = parts - range.count;
                });
        }
        return best;
    }

    /**
     * @brief The most promising spatial split, by the boxes of the references alone: cut at a plane, a box keeps its
     *        extent along the other axes, where the part of its triangle may be smaller.
     */
    auto find_box_split(const reference_range& range) const -> split_choice
    {
        // What starts in a bin and what ends in it.
        axis_bins<k_spatial_bins> entering(k_spatial_bins);
        axis_bins<k_spatial_bins> leaving(k_spatial_bins);
        const bin_grid grid(range.bounds, k_spatial_bins);
        const reference* references = buffers_[range.buffer].get() + range.begin;
        for(const reference* item = references; item != references + range.count; ++item)
        {
            const std::array<float, 4> first = grid.get_bins(item->min);
            const std::array<float, 4> last = grid.get_bins(item->max);
            for(uint32_t axis = 0; axis < 3; ++axis)
            {
                bin& start = entering[axis][uint32_t(first[axis])];
                start.bounds.grow(item->min, item->max);
                ++start.enter;
                bin& end = leaving[axis][uint32_t(last[axis])];
                end.bounds.grow(item->min, item->max);
                ++end.exit;
            }
        }
        const auto get_left_cost = [&](const lane_bounds& bounds, uint32_t count, uint32_t split, uint32_t axis)
        {
            lane_bounds below = bounds;
            below.max[int(axis)] = std::min(below.max[int(axis)], grid.get_plane(axis, split));
            return get_side_cost(below, count);
        };
        const auto get_right_cost = [&](const lane_bounds& bounds, uint32_t count, uint32_t split, uint32_t axis)
        {
            lane_bounds above = bounds;
            above.min[int(axis)] = std::max(above.min[int(axis)], grid.get_plane(axis, split));
            return get_side_cost(above, count);
        };
        return find_plane(range, entering, leaving, get_left_cost, get_right_cost);
    }

    /// What the spatial split @p choice costs with the triangles across its plane cut there.
    auto get_plane_cost(const reference_range& range, const split_choice& choice) const -> float
    {
        lane_bounds left;
        lane_bounds right;
        uint32_t left_count = 0;
        uint32_t right_count = 0;
        cut_at_plane(
            range,
            choice,
            [&](const reference& item)
            {
                left.grow(item.min, item.max);
                ++left_count;
            },
            [&](const reference& item)
            {
                right.grow(item.min, item.max);
                ++right_count;
            });
        if(left_count == 0 || right_count == 0)
        {
            return std::numeric_limits<float>::max();
        }
        return get_side_cost(left, left_count) + get_side_cost(right, right_count);
    }

    /// Hands @p add_left and @p add_right the references on their side of the plane of the spatial split @p choice, and
    /// of each reference across it the part there.
    template<typename AddLeft, typename AddRight>
    void cut_at_plane(const reference_range& range,
                      const split_choice& choice,
                      const AddLeft& add_left,
                      const AddRight& add_right) const
    {
        const uint32_t axis = choice.axis;
        const bin_grid grid(range.bounds, choice.bins);
        const float position = float(choice.position);
        const float plane = grid.get_plane(axis, choice.position);
        const reference* references = buffers_[range.buffer].get() + range.begin;
        for(const reference* item = references; item != references + range.count; ++item)
        {
            if(grid.get_bins(item->max)[axis] < position)
            {
                add_left(*item);
                continue;
            }
            if(grid.get_bins(item->min)[axis] >= position)
            {
                add_right(*item);
                continue;
            }
            reference below;
            reference above;
            const bool has_below = clip(*item, axis, plane, true, below);
            const bool has_above = clip(*item, axis, plane, false, above);
            if(has_above)
            {
                add_right(above);
            }
            if(has_below)
            {
                add_left(below);
            }
            else if(!has_above)
            {
                add_left(*item);
            }
        }
    }

    /**
     * @brief Grows the bins [@p first, @p last] of an axis, @p bins, by the parts of the triangle of @p item in each:
     *        by its corners, and by where its edges cross the planes between the bins, all moved into the reference's
     *        box.
     */
    void clip_into_bins(const reference& item,
                        uint32_t axis,
                        const bin_grid& grid,
                        uint32_t first,
                        uint32_t last,
                        bin* bins) const
    {
        const uint32_t triangle = item.get_triangle();
        const std::array<math::vec4, 3> corners = {get_corner(triangle, 0),
                                                   get_corner(triangle, 1),
                                                   get_corner(triangle, 2)};
        const std::array<float, 3> along = {math::get_lanes(corners[0])[axis],
                                            math::get_lanes(corners[1])[axis],
                                            math::get_lanes(corners[2])[axis]};
        const auto clamp = [&](const math::vec4& point)
        {
            return math::min(math::max(point, item.min), item.max);
        };
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            // A corner cut off by an earlier split lies past the reference's own bins. One on the node's far side is
            // where a bin past the last would begin.
            const float position = grid.get_position(axis, along[corner]);
            if(position >= float(first) && position <= float(last + 1u))
            {
                bins[std::min(uint32_t(position), last)].bounds.grow(clamp(corners[corner]));
            }
            const uint32_t next = corner == 2 ? 0u : corner + 1u;
            const bool is_rising = along[corner] < along[next];
            const math::vec4& from = is_rising ? corners[corner] : corners[next];
            const math::vec4& to = is_rising ? corners[next] : corners[corner];
            const float low = is_rising ? along[corner] : along[next];
            const float high = is_rising ? along[next] : along[corner];
            // The planes between low and high, of those that bound the reference's bins.
            const float low_position =
                std::min(float(last + 2u), std::max(float(first), grid.get_position(axis, low)));
            const uint32_t low_bin = uint32_t(low_position);
            const uint32_t first_plane = float(low_bin) < low_position ? low_bin + 1u : low_bin;
            const math::vec4 step = to - from;
            const float inverse = 1.0f / (high - low);
            for(uint32_t plane = first_plane; plane <= last + 1u; ++plane)
            {
                const float position_of_plane = grid.get_plane(axis, plane);
                if(!(position_of_plane < high))
                {
                    break;
                }
                const math::vec4 crossing = clamp(from + step * std::max(0.0f, (position_of_plane - low) * inverse));
                if(plane > first)
                {
                    bins[plane - 1u].bounds.grow(crossing);
                }
                if(plane <= last)
                {
                    bins[plane].bounds.grow(crossing);
                }
            }
        }
    }

    /// Fills the buffer a range is not in with the two sides of its split: the left from the front of the range's room,
    /// the right from its back.
    class side_writer
    {
    public:
        side_writer(const reference_range& range, std::array<std::unique_ptr<reference[]>, 2>& buffers)
            : range_(range)
            , room_(buffers[range.buffer ^ 1u].get())
            , left_(range.room_begin)
            , right_(range.room_end)
        {
        }

        void add_left(const reference& item)
        {
            room_[left_++] = item;
            grow(left_range_, item);
        }

        void add_right(const reference& item)
        {
            room_[--right_] = item;
            grow(right_range_, item);
        }

        /// The room left over is halved, whatever the sides hold: a small part of a mesh may need many splits, such as
        /// a bundle of long triangles.
        void finish(reference_range& left, reference_range& right)
        {
            left_range_.count = left_ - range_.room_begin;
            right_range_.count = range_.room_end - right_;
            left_range_.buffer = right_range_.buffer = range_.buffer ^ 1u;
            left_range_.begin = left_range_.room_begin = range_.room_begin;
            left_range_.room_end = right_range_.room_begin = left_ + (right_ - left_) / 2;
            right_range_.begin = right_;
            right_range_.room_end = range_.room_end;
            left = left_range_;
            right = right_range_;
        }

    private:
        static void grow(reference_range& side, const reference& item)
        {
            side.bounds.grow(item.min, item.max);
            side.centers.grow(item.get_center());
        }

        const reference_range& range_;
        reference* room_;
        uint32_t left_;
        uint32_t right_;
        reference_range left_range_;
        reference_range right_range_;
    };

    void partition_by_center(const reference_range& range,
                             const split_choice& choice,
                             reference_range& left,
                             reference_range& right)
    {
        const bin_grid grid(range.centers, choice.bins);
        const reference* references = buffers_[range.buffer].get() + range.begin;
        side_writer sides(range, buffers_);
        const float position = float(choice.position);
        for(const reference* item = references; item != references + range.count; ++item)
        {
            if(grid.get_bins(item->get_center())[choice.axis] < position)
            {
                sides.add_left(*item);
            }
            else
            {
                sides.add_right(*item);
            }
        }
        sides.finish(left, right);
    }

    /// Cuts each reference across the plane of @p choice into one on each side.
    void partition_at_plane(const reference_range& range,
                            const split_choice& choice,
                            reference_range& left,
                            reference_range& right)
    {
        side_writer sides(range, buffers_);
        cut_at_plane(
            range,
            choice,
            [&](const reference& item)
            {
                sides.add_left(item);
            },
            [&](const reference& item)
            {
                sides.add_right(item);
            });
        sides.finish(left, right);
    }

    /// The part of @p item below a plane, or above it. False when its triangle has none within the box of @p item.
    auto clip(const reference& item, uint32_t axis, float plane, bool is_below, reference& part) const -> bool
    {
        const uint32_t triangle = item.get_triangle();
        lane_bounds bounds;
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            const math::vec4 from = get_corner(triangle, corner);
            const math::vec4 to = get_corner(triangle, corner == 2 ? 0u : corner + 1u);
            const float from_along = math::get_lanes(from)[axis];
            const float to_along = math::get_lanes(to)[axis];
            if(is_below ? from_along <= plane : from_along >= plane)
            {
                bounds.grow(from);
            }
            if((from_along < plane && plane < to_along) || (to_along < plane && plane < from_along))
            {
                bounds.grow(from + (to - from) * ((plane - from_along) / (to_along - from_along)));
            }
        }
        const math::vec4 padding = math::max(math::abs(bounds.min), math::abs(bounds.max)) *
                                   (k_clip_padding_steps * std::numeric_limits<float>::epsilon());
        part.min = math::max(bounds.min - padding, item.min);
        part.max = math::min(bounds.max + padding, item.max);
        const std::array<float, 4> size = math::get_lanes(part.max - part.min);
        part.set_triangle(triangle);
        return size[0] >= 0.0f && size[1] >= 0.0f && size[2] >= 0.0f;
    }

    /// Splits the references in half by centroid along the axis they spread most on, where they are.
    void partition_at_median(const reference_range& range, reference_range& left, reference_range& right)
    {
        const std::array<float, 4> spread = math::get_lanes(range.centers.max - range.centers.min);
        const uint32_t axis =
            spread[0] > spread[1] ? (spread[0] > spread[2] ? 0u : 2u) : (spread[1] > spread[2] ? 1u : 2u);
        reference* references = buffers_[range.buffer].get() + range.begin;
        const uint32_t half = range.count / 2;
        std::nth_element(references,
                         references + half,
                         references + range.count,
                         [&](const reference& lhs, const reference& rhs)
                         {
                             return math::get_lanes(lhs.get_center())[axis] < math::get_lanes(rhs.get_center())[axis];
                         });
        side_writer sides(range, buffers_);
        for(uint32_t i = 0; i < range.count; ++i)
        {
            if(i < half)
            {
                sides.add_left(references[i]);
            }
            else
            {
                sides.add_right(references[i]);
            }
        }
        sides.finish(left, right);
    }

    const std::vector<math::vec3>& positions_;
    const std::vector<uint32_t>& indices_;
    float root_surface_ = 0.0f;
    ///< A split copies a range from one into the other, so a node needs no memory of its own.
    std::array<std::unique_ptr<reference[]>, 2> buffers_;
};

} // namespace

auto build_binary_tree(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& indices) -> binary_tree
{
    return binary_tree_builder(positions, indices).build();
}

} // namespace raytracing::detail
