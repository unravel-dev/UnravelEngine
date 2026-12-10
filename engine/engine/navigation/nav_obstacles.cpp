#include "nav_obstacles.h"

#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/navigation/ecs/components/nav_obstacle_component.h>
#include <engine/navigation/nav_sources.h>

#include <entt/entity/handle.hpp>
#include <entt/entity/registry.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace unravel
{

namespace
{
/// Below this far from the vertical, an upright round shape blocks a cylinder of ground.
constexpr float nav_obstacle_upright_cos = 0.97f;

/// The id of @p entity, or a number made from its handle for an entity without one.
auto get_nav_obstacle_uuid(entt::handle entity) -> hpp::uuid
{
    if(const auto* id = entity.try_get<id_component>(); id != nullptr && !id->id.is_nil())
    {
        return id->id;
    }
    std::array<uint8_t, 16> bytes{};
    const auto value = uint32_t(entt::to_integral(entity.entity()));
    for(size_t i = 0; i < sizeof(value); ++i)
    {
        bytes[i] = uint8_t(value >> (8u * i));
    }
    return hpp::uuid(bytes);
}

/// The ground under the box of @p half_extents about the origin of @p world, as a convex mark.
auto make_nav_box_mark(const math::mat4& world, const math::vec3& half_extents) -> nav_area_mark
{
    nav_area_mark mark;
    mark.shape = nav_area_mark::shape_kind::convex;
    mark.area = nav_area::not_walkable;
    mark.min_y = std::numeric_limits<float>::max();
    mark.max_y = -std::numeric_limits<float>::max();
    std::vector<math::vec2> points;
    points.reserve(8);
    for(int corner = 0; corner < 8; ++corner)
    {
        const math::vec3 local((corner & 1) != 0 ? half_extents.x : -half_extents.x,
                               (corner & 2) != 0 ? half_extents.y : -half_extents.y,
                               (corner & 4) != 0 ? half_extents.z : -half_extents.z);
        const math::vec3 placed = math::vec3(world * math::vec4(local, 1.0f));
        points.emplace_back(placed.x, placed.z);
        mark.min_y = std::min(mark.min_y, placed.y);
        mark.max_y = std::max(mark.max_y, placed.y);
    }
    mark.footprint = get_nav_convex_outline(std::move(points));
    return mark;
}

/// The ground under an upright cylinder about the origin of @p world: @p radius across, @p half_height up and down.
auto make_nav_cylinder_mark(const math::mat4& world, float radius, float half_height) -> nav_area_mark
{
    nav_area_mark mark;
    mark.shape = nav_area_mark::shape_kind::cylinder;
    mark.area = nav_area::not_walkable;
    const math::vec3 middle = math::vec3(world[3]);
    mark.base = middle - math::vec3(0.0f, half_height, 0.0f);
    mark.radius = radius;
    mark.height = half_height * 2.0f;
    return mark;
}

/**
 * @brief The ground under a round shape along the local y axis of @p world: @p radius across and @p length long, with
 * @p capped round ends. Upright, a cylinder; turned off the vertical, the box round it.
 */
auto make_nav_round_mark(const math::mat4& world, float radius, float length, bool capped) -> nav_area_mark
{
    const math::vec3 across_x = math::vec3(world[0]);
    const math::vec3 along = math::vec3(world[1]);
    const math::vec3 across_z = math::vec3(world[2]);
    const float stretch = std::max(math::length(across_x), math::length(across_z));
    const float along_length = math::length(along);
    const float half_length = length * 0.5f * along_length + (capped ? radius * stretch : 0.0f);
    if(along_length > 1e-6f && std::abs(along.y / along_length) >= nav_obstacle_upright_cos)
    {
        return make_nav_cylinder_mark(world, radius * stretch, half_length);
    }
    const float half_along = along_length > 1e-6f ? half_length / along_length : 0.0f;
    return make_nav_box_mark(world, math::vec3(radius, half_along, radius));
}

/// The mark of one of a body's colliders.
auto make_nav_collider_mark(const nav_source& source) -> nav_area_mark
{
    switch(source.kind)
    {
        case nav_source_kind::box:
            return make_nav_box_mark(source.world, source.size * 0.5f);
        case nav_source_kind::sphere:
            return make_nav_cylinder_mark(source.world, source.size.x, source.size.x);
        case nav_source_kind::capsule:
            return make_nav_round_mark(source.world, source.size.x, source.size.y, true);
        case nav_source_kind::cylinder:
            return make_nav_round_mark(source.world, source.size.x, source.size.y, false);
        default:
            break;
    }
    // A mesh: the box of its bounds.
    const math::vec3 middle = (source.bounds.min + source.bounds.max) * 0.5f;
    return make_nav_box_mark(math::translate(math::mat4(1.0f), middle), (source.bounds.max - source.bounds.min) * 0.5f);
}

/// Where @p mark reaches, in world space.
auto get_nav_mark_bounds(const nav_area_mark& mark) -> math::bbox
{
    math::bbox bounds;
    if(mark.shape == nav_area_mark::shape_kind::cylinder)
    {
        bounds.add_point(mark.base - math::vec3(mark.radius, 0.0f, mark.radius));
        bounds.add_point(mark.base + math::vec3(mark.radius, mark.height, mark.radius));
        return bounds;
    }
    for(const auto& point : mark.footprint)
    {
        bounds.add_point(math::vec3(point.x, mark.min_y, point.y));
        bounds.add_point(math::vec3(point.x, mark.max_y, point.y));
    }
    return bounds;
}

/// The z of the cross product of @p b - @p a and @p c - @p a: positive when the three turn left.
auto get_nav_outline_turn(const math::vec2& a, const math::vec2& b, const math::vec2& c) -> float
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}
} // namespace

auto get_nav_convex_outline(std::vector<math::vec2> points) -> std::vector<math::vec2>
{
    std::sort(points.begin(),
              points.end(),
              [](const math::vec2& lhs, const math::vec2& rhs)
              {
                  return lhs.x < rhs.x || (lhs.x == rhs.x && lhs.y < rhs.y);
              });
    points.erase(std::unique(points.begin(), points.end()), points.end());
    if(points.size() < 3)
    {
        return points;
    }
    // The lower chain left to right, then the upper chain back.
    std::vector<math::vec2> outline(points.size() * 2);
    size_t count = 0;
    for(const auto& point : points)
    {
        while(count >= 2 && get_nav_outline_turn(outline[count - 2], outline[count - 1], point) <= 0.0f)
        {
            --count;
        }
        outline[count++] = point;
    }
    const size_t lower = count + 1;
    for(size_t i = points.size() - 1; i-- > 0;)
    {
        while(count >= lower && get_nav_outline_turn(outline[count - 2], outline[count - 1], points[i]) <= 0.0f)
        {
            --count;
        }
        outline[count++] = points[i];
    }
    outline.resize(count - 1);
    return outline;
}

void gather_nav_obstacle_colliders(entt::handle entity, std::vector<nav_source>& out)
{
    gather_nav_collider_shapes(entity, out);
    const auto* transform = entity.try_get<transform_component>();
    if(transform == nullptr)
    {
        return;
    }
    for(const auto& child : transform->get_children())
    {
        // A child with a Nav Obstacle of its own is that obstacle's.
        if(child && !child.all_of<nav_obstacle_component>())
        {
            gather_nav_obstacle_colliders(child, out);
        }
    }
}

auto get_nav_obstacle_marks(entt::handle entity) -> nav_obstacle_marks
{
    const auto& obstacle = entity.get<nav_obstacle_component>();
    const auto& transform = entity.get<transform_component>();
    nav_obstacle_marks result;
    result.id = get_nav_obstacle_uuid(entity);
    std::vector<nav_source> colliders;
    if(obstacle.shape == nav_obstacle_shape::from_collider)
    {
        gather_nav_obstacle_colliders(entity, colliders);
    }
    for(const auto& collider : colliders)
    {
        result.marks.push_back(make_nav_collider_mark(collider));
    }
    if(colliders.empty())
    {
        math::mat4 world = math::translate(math::mat4(1.0f), transform.get_position_global());
        world = world * math::mat4_cast(transform.get_rotation_global());
        world = math::scale(world, transform.get_scale_global());
        world = math::translate(world, obstacle.center);
        const math::vec3 half = math::abs(obstacle.size) * 0.5f;
        if(obstacle.shape == nav_obstacle_shape::cylinder)
        {
            // Upright whatever the entity's turn: the cylinder's size scales with the entity.
            const math::vec3 scale = math::abs(transform.get_scale_global());
            const math::vec3 middle = math::vec3(world[3]);
            result.marks.push_back(make_nav_cylinder_mark(math::translate(math::mat4(1.0f), middle),
                                                          half.x * std::max(scale.x, scale.z),
                                                          half.y * scale.y));
        }
        else
        {
            result.marks.push_back(make_nav_box_mark(world, half));
        }
    }
    for(const auto& mark : result.marks)
    {
        const math::bbox bounds = get_nav_mark_bounds(mark);
        if(bounds.is_populated())
        {
            result.bounds.add_point(bounds.min);
            result.bounds.add_point(bounds.max);
        }
    }
    const uint64_t hash = hash_nav_area_marks(result.marks);
    result.hash = hash != 0 ? hash : 1;
    return result;
}

auto are_nav_obstacle_marks_near(const nav_obstacle_marks& lhs, const nav_obstacle_marks& rhs, float tolerance) -> bool
{
    if(lhs.marks.size() != rhs.marks.size())
    {
        return false;
    }
    const auto is_near = [tolerance](float a, float b)
    {
        return std::abs(a - b) <= tolerance;
    };
    for(size_t i = 0; i < lhs.marks.size(); ++i)
    {
        const auto& a = lhs.marks[i];
        const auto& b = rhs.marks[i];
        if(a.shape != b.shape || a.footprint.size() != b.footprint.size())
        {
            return false;
        }
        if(a.shape == nav_area_mark::shape_kind::cylinder)
        {
            if(math::distance(a.base, b.base) > tolerance || !is_near(a.radius, b.radius) || !is_near(a.height, b.height))
            {
                return false;
            }
            continue;
        }
        if(!is_near(a.min_y, b.min_y) || !is_near(a.max_y, b.max_y))
        {
            return false;
        }
        for(size_t p = 0; p < a.footprint.size(); ++p)
        {
            if(math::distance(a.footprint[p], b.footprint[p]) > tolerance)
            {
                return false;
            }
        }
    }
    return true;
}

} // namespace unravel
