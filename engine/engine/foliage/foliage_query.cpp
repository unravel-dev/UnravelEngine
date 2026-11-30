#include "foliage_query.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/foliage/ecs/components/foliage_component.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace unravel
{

namespace
{
/// The lengths @p world gives its three axes.
auto get_query_axis_scales(const math::mat4& world) -> math::vec3
{
    return {math::length(math::vec3(world[0])), math::length(math::vec3(world[1])), math::length(math::vec3(world[2]))};
}

/// Whether @p radius bounds a circle: 0 or more and finite.
auto is_bounded_radius(float radius) -> bool
{
    return radius >= 0.0f && std::isfinite(radius);
}

/// Whether every coordinate of @p point is finite.
auto is_finite_point(const math::vec3& point) -> bool
{
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

/// The grid coordinate of the cell holding component-space @p value on a grid of @p size, clamped to half the range a
/// grid place holds so a walk over a range of them never overflows.
auto get_query_grid_coordinate(double value, double size) -> int32_t
{
    constexpr double low = double(std::numeric_limits<int32_t>::min() / 2);
    constexpr double high = double(std::numeric_limits<int32_t>::max() / 2);
    return int32_t(std::clamp(std::floor(value / size), low, high));
}

/// The rectangle of grid places a circle covers.
struct query_cell_range
{
    int32_t x0 = 0;
    int32_t x1 = -1;
    int32_t z0 = 0;
    int32_t z1 = -1;

    /// How many grid places the rectangle holds.
    auto count() const -> double
    {
        return (double(x1) - double(x0) + 1.0) * (double(z1) - double(z0) + 1.0);
    }
};

/// The grid places of @p store that the square around the circle of @p radius around component-space @p centre covers.
auto get_query_cell_range(const foliage_store& store, const math::vec3& centre, float radius) -> query_cell_range
{
    const double size = store.get_cell_size();
    return {get_query_grid_coordinate(double(centre.x) - double(radius), size),
            get_query_grid_coordinate(double(centre.x) + double(radius), size),
            get_query_grid_coordinate(double(centre.z) - double(radius), size),
            get_query_grid_coordinate(double(centre.z) + double(radius), size)};
}

/// Whether the square of @p cell on a grid of @p size meets the circle of @p radius around @p centre.
auto does_cell_meet_circle(const foliage_cell& cell, float size, const math::vec3& centre, float radius) -> bool
{
    return foliage_square_meets_circle(math::vec2(float(cell.x), float(cell.z)) * size, math::vec2(size), centre, radius);
}

/// Whether @p world keeps the component's up axis pointing up: a world column is then a column of the component too.
auto is_upright_world(const math::mat4& world) -> bool
{
    const math::vec3 up = math::vec3(world[1]);
    const float length = math::length(up);
    return length > 0.0f && up.y / length >= 0.9999f;
}

/// @p rotation, a turn that may mirror, made a proper turn by flipping its x axis, so its up axis is kept.
auto unmirror_rotation(math::mat3 rotation) -> math::mat3
{
    if(math::determinant(rotation) < 0.0f)
    {
        rotation[0] = -rotation[0];
    }
    return rotation;
}

/// Whether @p plant is of the kind @p params looks for, wherever it stands: its type, not thinned, not hidden.
auto is_query_kind(const foliage_placement& plant, const foliage_query_params& params) -> bool
{
    if(params.type >= 0 && int32_t(plant.type) != params.type)
    {
        return false;
    }
    if(params.density < 1.0f && foliage_thinning_rank(plant.id) >= params.density)
    {
        return false;
    }
    return params.hidden == nullptr || params.hidden->count(plant.id) == 0;
}

/// The squared distance from the query's centre that @p params ranks world @p position by: across x and z for a column.
auto get_query_distance2(const math::vec3& position, const foliage_query_params& params) -> float
{
    const math::vec3 offset = position - params.centre;
    const float across = offset.x * offset.x + offset.z * offset.z;
    return params.shape == foliage_query_shape::column ? across : across + offset.y * offset.y;
}

/// A plant a query found, and its squared distance from the centre.
struct query_hit
{
    float distance2 = 0.0f;
    foliage_placement plant;
};

/// Nearer first; the lower id first at the same distance, so a query's answer does not depend on the cell order.
auto is_nearer_hit(const query_hit& a, const query_hit& b) -> bool
{
    return a.distance2 < b.distance2 || (a.distance2 == b.distance2 && a.plant.id < b.plant.id);
}

/// Adds @p hit to @p hits, a heap with the farthest hit on top, keeping the @p limit nearest.
void keep_nearest_hit(std::vector<query_hit>& hits, const query_hit& hit, size_t limit)
{
    if(hits.size() < limit)
    {
        hits.push_back(hit);
        std::push_heap(hits.begin(), hits.end(), is_nearer_hit);
        return;
    }
    if(is_nearer_hit(hit, hits.front()))
    {
        std::pop_heap(hits.begin(), hits.end(), is_nearer_hit);
        hits.back() = hit;
        std::push_heap(hits.begin(), hits.end(), is_nearer_hit);
    }
}
} // namespace

auto get_foliage_component_world(const foliage_component& component) -> math::mat4
{
    const auto owner = component.get_owner();
    const auto* transform = owner ? owner.try_get<transform_component>() : nullptr;
    return transform != nullptr ? math::mat4(transform->get_transform_global().get_matrix()) : math::mat4(1.0f);
}

auto get_foliage_world_max_scale(const math::mat4& world) -> float
{
    const math::vec3 scales = get_query_axis_scales(world);
    return std::max({scales.x, scales.y, scales.z});
}

auto get_foliage_world_min_scale(const math::mat4& world) -> float
{
    const math::vec3 scales = get_query_axis_scales(world);
    return std::max(std::min({scales.x, scales.y, scales.z}), 1e-6f);
}

auto foliage_to_world(const math::mat4& world, const foliage_placement& placement) -> foliage_world_instance
{
    foliage_world_instance item;
    item.id = placement.id;
    item.type = placement.type;
    item.position = math::vec3(world * math::vec4(placement.position, 1.0f));
    item.scale = placement.scale * get_foliage_world_max_scale(world);
    math::mat3 rotation = math::mat3(world) * foliage_rotation(placement.up, placement.yaw);
    for(int column = 0; column < 3; ++column)
    {
        const float length = math::length(rotation[column]);
        rotation[column] = length > 0.0f ? rotation[column] / length : rotation[column];
    }
    item.rotation = math::normalize(math::quat_cast(unmirror_rotation(rotation)));
    foliage_decompose_rotation(item.rotation, item.up, item.yaw);
    return item;
}

auto foliage_to_local(const math::mat4& world, const foliage_world_instance& item) -> foliage_placement
{
    const math::mat4 inverse = glm::inverse(world);
    foliage_placement placement;
    placement.position = math::vec3(inverse * math::vec4(item.position, 1.0f));
    const float world_scale = get_foliage_world_max_scale(world);
    placement.scale = world_scale > 0.0f ? item.scale / world_scale : item.scale;
    // The plant's turn, carried into the component's space and taken apart there again.
    math::mat3 rotation = math::mat3(inverse) * foliage_rotation(math::normalize(item.up), item.yaw);
    for(int column = 0; column < 3; ++column)
    {
        const float length = math::length(rotation[column]);
        rotation[column] = length > 0.0f ? rotation[column] / length : rotation[column];
    }
    foliage_decompose_rotation(math::quat_cast(unmirror_rotation(rotation)), placement.up, placement.yaw);
    placement.type = item.type;
    placement.id = item.id;
    placement.flags = foliage_flag_painted;
    return placement;
}

auto foliage_cells_near(const foliage_store& store, const math::vec3& centre, float radius) -> std::vector<size_t>
{
    const auto& held = store.get_cells();
    std::vector<size_t> cells;
    if(!is_bounded_radius(radius))
    {
        cells.resize(held.size());
        std::iota(cells.begin(), cells.end(), size_t{0});
        return cells;
    }
    if(!is_finite_point(centre))
    {
        return cells;
    }
    const auto range = get_query_cell_range(store, centre, radius);
    if(range.count() > double(held.size()))
    {
        // A circle wider than the store: each held cell is tested, never each place on the grid.
        for(size_t c = 0; c < held.size(); ++c)
        {
            if(does_cell_meet_circle(held[c], store.get_cell_size(), centre, radius))
            {
                cells.push_back(c);
            }
        }
        return cells;
    }
    for(int32_t z = range.z0; z <= range.z1; ++z)
    {
        for(int32_t x = range.x0; x <= range.x1; ++x)
        {
            const int index = store.find_cell(x, z);
            if(index >= 0)
            {
                cells.push_back(size_t(index));
            }
        }
    }
    return cells;
}

auto query_foliage(const foliage_store& store, const math::mat4& world, const foliage_query_params& params)
    -> std::vector<foliage_world_instance>
{
    std::vector<foliage_world_instance> found;
    if(params.limit == 0 || !is_finite_point(params.centre))
    {
        return found;
    }
    const bool everywhere = !is_bounded_radius(params.radius);
    // A column of a tilted component slants through its cells: every cell is read, and each plant tested in the world.
    const bool reads_every_cell = everywhere || (params.shape == foliage_query_shape::column && !is_upright_world(world));
    const math::vec3 centre_local = math::vec3(glm::inverse(world) * math::vec4(params.centre, 1.0f));
    const float local_radius = reads_every_cell ? -1.0f : params.radius / get_foliage_world_min_scale(world);
    const float radius2 = params.radius * params.radius;
    std::vector<query_hit> hits;
    for(const size_t index : foliage_cells_near(store, centre_local, local_radius))
    {
        for(const auto& plant : store.decode_cell(index))
        {
            if(!is_query_kind(plant, params))
            {
                continue;
            }
            const float distance2 = get_query_distance2(math::vec3(world * math::vec4(plant.position, 1.0f)), params);
            if(std::isfinite(distance2) && (everywhere || distance2 <= radius2))
            {
                keep_nearest_hit(hits, {distance2, plant}, params.limit);
            }
        }
    }
    std::sort_heap(hits.begin(), hits.end(), is_nearer_hit);
    found.reserve(hits.size());
    for(const auto& hit : hits)
    {
        found.push_back(foliage_to_world(world, hit.plant));
    }
    return found;
}

} // namespace unravel
