#include "triangle_scene.h"

#include "closest_point.h"
#include "detail/binned_split.h"
#include "detail/lane_box.h"
#include "detail/scene_backend.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <utility>

namespace raytracing
{
namespace
{

/// A backend of @p kind, which this build has.
auto make_backend(backend kind) -> std::unique_ptr<detail::scene_backend>
{
#if defined(RAYTRACING_WITH_EMBREE)
    if(kind == backend::embree)
    {
        return detail::make_embree_scene();
    }
#endif
    return detail::make_native_scene();
}

} // namespace

triangle_scene::triangle_scene() = default;
triangle_scene::~triangle_scene() = default;
triangle_scene::triangle_scene(triangle_scene&& other) noexcept = default;
auto triangle_scene::operator=(triangle_scene&& other) noexcept -> triangle_scene& = default;

auto triangle_scene::build(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& indices, backend kind)
    -> bool
{
    implementation_.reset();
    normals_.clear();
    backend_ = kind;
    const size_t triangle_count = indices.size() / 3;
    const bool has_bad_index = std::any_of(indices.begin(),
                                           indices.end(),
                                           [&](uint32_t index)
                                           {
                                               return index >= positions.size();
                                           });
    if(triangle_count == 0 || has_bad_index || !is_backend_available(kind))
    {
        return false;
    }
    normals_.resize(triangle_count);
    for(size_t t = 0; t < triangle_count; ++t)
    {
        const math::vec3& a = positions[indices[t * 3 + 0]];
        const math::vec3& b = positions[indices[t * 3 + 1]];
        const math::vec3& c = positions[indices[t * 3 + 2]];
        const math::vec3 n = math::cross(b - a, c - a);
        const float length = math::length(n);
        normals_[t] = length > 0.0f ? n / length : math::vec3(0.0f, 0.0f, 1.0f);
    }
    std::unique_ptr<detail::scene_backend> implementation = make_backend(kind);
    if(!implementation->build(positions, indices))
    {
        return false;
    }
    implementation_ = std::move(implementation);
    return true;
}

auto triangle_scene::get_backend() const -> backend
{
    return backend_;
}

auto triangle_scene::intersect(const math::vec3& origin,
                               const math::vec3& direction,
                               float t_near,
                               uint32_t skip_triangle,
                               float t_far) const -> ray_hit
{
    if(implementation_ == nullptr)
    {
        ray_hit miss;
        miss.t = t_far;
        return miss;
    }
    return implementation_->intersect(origin, direction, t_near, skip_triangle, t_far);
}

void triangle_scene::intersect(hpp::span<const ray> rays, hpp::span<ray_hit> hits) const
{
    if(implementation_ == nullptr)
    {
        for(size_t i = 0; i < rays.size(); ++i)
        {
            hits[i] = {};
            hits[i].t = rays[i].t_far;
        }
        return;
    }
    implementation_->intersect(rays, hits);
}

auto triangle_scene::collect_triangles(const math::bbox& region, float reach, hpp::span<uint32_t> out) const -> uint32_t
{
    return implementation_ != nullptr ? implementation_->collect_triangles(region, reach, out) : 0u;
}

auto triangle_scene::get_normal(uint32_t triangle) const -> const math::vec3&
{
    return normals_[triangle];
}

auto triangle_scene::export_gpu_tree(gpu_tree& out) const -> bool
{
    out = {};
    return implementation_ != nullptr && implementation_->export_gpu_tree(out);
}

namespace
{

/// The most bins the boxes' centres fall into along each axis. Few boxes take fewer, a base and one for every two.
constexpr uint32_t k_box_bins = 16;
constexpr uint32_t k_box_bins_base = 4;

/// Nodes this many levels below the root and deeper split in halves by count, which bounds the tree's depth.
constexpr uint32_t k_max_cost_split_level = 12;

/// Builds a gpu_tree whose leaves are single boxes (build_gpu_box_tree).
class gpu_box_tree_builder
{
public:
    gpu_box_tree_builder(hpp::span<const math::bbox> boxes, gpu_tree& out)
        : out_(out)
    {
        items_.reserve(boxes.size());
        for(const math::bbox& box : boxes)
        {
            items_.push_back({{math::vec4(box.min, 0.0f), math::vec4(box.max, 0.0f)}, uint32_t(items_.size())});
        }
    }

    void build()
    {
        build_node(make_group(0, uint32_t(items_.size())), 0);
    }

private:
    struct item
    {
        detail::lane_bounds bounds;
        uint32_t box = 0;

        /// Twice the box's centre.
        auto get_center() const -> math::vec4
        {
            return bounds.min + bounds.max;
        }
    };

    /// The items [first, first + count), and what holds their boxes and their centres (item::get_center).
    struct group
    {
        uint32_t first = 0;
        uint32_t count = 0;
        detail::lane_bounds bounds;
        detail::lane_bounds centers;
    };

    auto make_group(uint32_t first, uint32_t count) const -> group
    {
        group made{first, count, {}, {}};
        for(uint32_t i = first; i < first + count; ++i)
        {
            made.bounds.grow(items_[i].bounds);
            made.centers.grow(items_[i].get_center());
        }
        return made;
    }

    /// Splits @p range where rays pay least for its two sides, by the surface area heuristic. False where its centres
    /// all fall into one bin.
    auto split_by_cost(const group& range, std::array<group, 2>& sides) -> bool
    {
        const uint32_t bin_count = std::min(k_box_bins, k_box_bins_base + range.count / 2);
        const detail::bin_grid grid(range.centers, bin_count);
        detail::axis_bins<k_box_bins> bins(bin_count);
        for(uint32_t i = range.first; i < range.first + range.count; ++i)
        {
            const std::array<float, 4> places = grid.get_bins(items_[i].get_center());
            for(uint32_t axis = 0; axis < 3; ++axis)
            {
                detail::bin& target = bins[axis][uint32_t(places[axis])];
                target.bounds.grow(items_[i].bounds);
                ++target.enter;
            }
        }
        const auto get_cost = [](const detail::lane_bounds& bounds, uint32_t count, uint32_t)
        {
            return bounds.get_surface() * float(count);
        };
        float cost = std::numeric_limits<float>::infinity();
        uint32_t split_axis = 0;
        uint32_t split_bin = 0;
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            detail::sweep_bins<&detail::bin::enter, k_box_bins>(bins[axis],
                                                                bins[axis],
                                                                bin_count,
                                                                cost,
                                                                get_cost,
                                                                get_cost,
                                                                [&](uint32_t position, uint32_t)
                                                                {
                                                                    split_axis = axis;
                                                                    split_bin = position;
                                                                });
        }
        if(split_bin == 0)
        {
            return false;
        }
        sides = partition(range, grid, split_axis, split_bin);
        sides[0].bounds = bins.get_bounds(split_axis, 0, split_bin);
        sides[1].bounds = bins.get_bounds(split_axis, split_bin, bin_count);
        return true;
    }

    /// Moves the items of @p range before bin @p bin of @p axis to its front. The bounds of the two sides are left out.
    auto partition(const group& range,
                   const detail::bin_grid& grid,
                   uint32_t axis,
                   uint32_t bin) -> std::array<group, 2>
    {
        std::array<group, 2> sides;
        uint32_t left_end = range.first;
        uint32_t right_begin = range.first + range.count;
        while(left_end < right_begin)
        {
            const math::vec4 center = items_[left_end].get_center();
            if(grid.get_bins(center)[axis] < float(bin))
            {
                sides[0].centers.grow(center);
                ++left_end;
            }
            else
            {
                sides[1].centers.grow(center);
                std::swap(items_[left_end], items_[--right_begin]);
            }
        }
        sides[0].first = range.first;
        sides[0].count = left_end - range.first;
        sides[1].first = left_end;
        sides[1].count = range.count - sides[0].count;
        return sides;
    }

    /// Splits @p range by cost or, past @ref k_max_cost_split_level levels and where that finds nothing, in halves by
    /// count.
    auto split(const group& range, uint32_t level) -> std::array<group, 2>
    {
        std::array<group, 2> sides;
        if(range.count > 2 && level < k_max_cost_split_level && split_by_cost(range, sides))
        {
            return sides;
        }
        const uint32_t half = range.count / 2;
        return {make_group(range.first, half), make_group(range.first + half, range.count - half)};
    }

    /// The groups of @p range a node holds, @p count of them: each box alone when there are no more than lanes, else
    /// the range split in two, then whichever group rays meet most, until the lanes are full.
    auto get_groups(const group& range, uint32_t level, uint32_t& count) -> std::array<group, gpu_tree::lanes>
    {
        std::array<group, gpu_tree::lanes> groups;
        if(range.count <= gpu_tree::lanes)
        {
            for(count = 0; count < range.count; ++count)
            {
                groups[count] = make_group(range.first + count, 1);
            }
            return groups;
        }
        groups[0] = range;
        for(count = 1; count < gpu_tree::lanes; ++count)
        {
            group& widest = get_widest(groups, count);
            const std::array<group, 2> sides = split(widest, level);
            widest = sides[0];
            groups[count] = sides[1];
        }
        return groups;
    }

    /// Of the first @p count of @p groups, the one with the largest surface among those of more than one box: more
    /// boxes than lanes leave one such until the lanes are full.
    static auto get_widest(std::array<group, gpu_tree::lanes>& groups, uint32_t count) -> group&
    {
        group* widest = nullptr;
        for(uint32_t i = 0; i < count; ++i)
        {
            const bool is_wider = widest == nullptr || groups[i].bounds.get_surface() > widest->bounds.get_surface();
            if(groups[i].count > 1 && is_wider)
            {
                widest = &groups[i];
            }
        }
        return *widest;
    }

    auto build_node(const group& range, uint32_t level) -> uint32_t
    {
        const uint32_t node = uint32_t(out_.node_children.size() / gpu_tree::lanes);
        out_.node_children.resize(out_.node_children.size() + gpu_tree::lanes);
        out_.node_bounds.resize(out_.node_bounds.size() + gpu_tree::bounds_rows);
        std::array<math::vec4, gpu_tree::bounds_rows> rows{};
        std::array<uint32_t, gpu_tree::lanes> children{};
        uint32_t group_count = 0;
        const auto groups = get_groups(range, level, group_count);
        for(uint32_t lane = 0; lane < gpu_tree::lanes; ++lane)
        {
            math::bbox bounds;
            children[lane] = gpu_tree::empty_child;
            if(lane < group_count)
            {
                const group& part = groups[lane];
                bounds = math::bbox(math::vec3(part.bounds.min), math::vec3(part.bounds.max));
                children[lane] =
                    part.count == 1 ? gpu_tree::make_leaf(items_[part.first].box, 1) : build_node(part, level + 1);
            }
            gpu_tree::set_lane_bounds(rows, lane, bounds);
        }
        std::copy(rows.begin(), rows.end(), out_.node_bounds.begin() + ptrdiff_t(node) * gpu_tree::bounds_rows);
        std::copy(children.begin(), children.end(), out_.node_children.begin() + ptrdiff_t(node) * gpu_tree::lanes);
        return node;
    }

    gpu_tree& out_;
    std::vector<item> items_;
};

} // namespace

auto build_gpu_box_tree(hpp::span<const math::bbox> boxes) -> gpu_tree
{
    gpu_tree tree;
    gpu_box_tree_builder(boxes, tree).build();
    return tree;
}

namespace
{

/// Subtrees a search for the nearest triangle keeps for later: a node leaves three behind, the trees are a few dozen
/// levels deep.
constexpr uint32_t k_nearest_stack_size = 256;

/// A child of a node, by its child word, and the square of how far the point lies from its box.
struct near_child
{
    uint32_t child;
    float distance_squared;
};

/// The children of a node, the farthest first.
struct near_children
{
    std::array<near_child, gpu_tree::lanes> items;
    uint32_t count = 0;
};

/// The children of node @p node of @p tree by how far @p point, spread over the lanes of each axis, lies from them.
auto get_near_children(const gpu_tree& tree, uint32_t node, const std::array<math::vec4, 3>& point) -> near_children
{
    const math::vec4* rows = tree.node_bounds.data() + size_t(node) * gpu_tree::bounds_rows;
    const auto distances = detail::get_gap_squared(rows[0], rows[2], rows[4], rows[1], rows[3], rows[5], point, point);
    near_children children;
    for(uint32_t lane = 0; lane < gpu_tree::lanes; ++lane)
    {
        const uint32_t child = tree.node_children[size_t(node) * gpu_tree::lanes + lane];
        if(child != gpu_tree::empty_child)
        {
            children.items[children.count++] = {child, distances[lane]};
        }
    }
    std::sort(children.items.begin(),
              children.items.begin() + children.count,
              [](const near_child& a, const near_child& b)
              {
                  return a.distance_squared > b.distance_squared;
              });
    return children;
}

/// The square of how far @p point lies from the nearest triangle of leaf @p leaf of @p tree.
auto get_leaf_distance_squared(const gpu_tree& tree, uint32_t leaf, const math::vec3& point) -> float
{
    float nearest = std::numeric_limits<float>::infinity();
    const uint32_t first = gpu_tree::get_child_index(leaf);
    for(uint32_t block = first; block < first + gpu_tree::get_leaf_blocks(leaf); ++block)
    {
        const math::vec4* rows = tree.block_corners.data() + size_t(block) * gpu_tree::corner_rows;
        for(uint32_t lane = 0; lane < gpu_tree::lanes; ++lane)
        {
            const math::vec3 a(rows[0][lane], rows[1][lane], rows[2][lane]);
            const math::vec3 b(rows[3][lane], rows[4][lane], rows[5][lane]);
            const math::vec3 c(rows[6][lane], rows[7][lane], rows[8][lane]);
            const math::vec3 offset = point - closest_point_on_triangle(point, a, b, c).point;
            // A triangle without an area may give no number, which std::min leaves out.
            nearest = std::min(nearest, math::dot(offset, offset));
        }
    }
    return nearest;
}

} // namespace

auto get_distance(const gpu_tree& tree, const math::vec3& point, float enough) -> float
{
    const std::array<math::vec4, 3> point_lanes = {math::vec4(point.x), math::vec4(point.y), math::vec4(point.z)};
    float nearest = std::numeric_limits<float>::infinity();
    std::array<near_child, k_nearest_stack_size> stack;
    uint32_t stack_size = 0;
    if(!tree.node_children.empty())
    {
        stack[stack_size++] = {0u, 0.0f};
    }
    while(stack_size > 0 && nearest > enough * enough)
    {
        const near_child current = stack[--stack_size];
        if(current.distance_squared >= nearest)
        {
            continue;
        }
        if(gpu_tree::get_leaf_blocks(current.child) > 0)
        {
            nearest = std::min(nearest, get_leaf_distance_squared(tree, current.child, point));
            continue;
        }
        // The nearest child goes on the stack last, so the search looks into it first.
        const near_children children = get_near_children(tree, current.child, point_lanes);
        assert(stack_size + children.count <= stack.size());
        std::copy_n(children.items.begin(), children.count, stack.begin() + stack_size);
        stack_size += children.count;
    }
    return std::sqrt(nearest);
}

} // namespace raytracing
