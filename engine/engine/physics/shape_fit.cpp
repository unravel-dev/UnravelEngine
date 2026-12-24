#include "shape_fit.h"

#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/joint_component.h>

#include <algorithm>

namespace unravel
{

namespace
{
/// The size, in meters, below which a mesh counts as flat along an axis.
constexpr float FLAT_MESH_SIZE = 0.001f;

/// The box of @p bounds, given a thickness along the axes the mesh is flat on: down from a floor, both ways from a wall.
auto make_box_for_bounds(const math::bbox& bounds) -> physics_box_shape
{
    physics_box_shape box;
    box.center = bounds.get_center();
    box.extends = bounds.get_dimensions();
    if(box.extends.y < FLAT_MESH_SIZE)
    {
        box.center.y = bounds.max.y - FLAT_MESH_SHAPE_THICKNESS * 0.5f;
    }
    for(int axis = 0; axis < 3; ++axis)
    {
        if(box.extends[axis] < FLAT_MESH_SIZE)
        {
            box.extends[axis] = FLAT_MESH_SHAPE_THICKNESS;
        }
    }
    return box;
}

auto lacks_mesh(const physics_compound_shape& entry) -> bool
{
    const auto* shape = hpp::get_if<physics_mesh_shape>(&entry.shape);
    return shape != nullptr && shape->mesh_asset.id().empty();
}

/// Whether a joint of @p entity's registry holds its body.
auto is_held_by_joint(entt::handle entity) -> bool
{
    auto joints = entity.registry()->view<joint_component>();
    return std::any_of(joints.begin(),
                       joints.end(),
                       [&](entt::entity holder)
                       {
                           auto& joint = joints.get<joint_component>(holder);
                           return joint.get_body_a() == entity || joint.get_resolved_body_b() == entity;
                       });
}
} // namespace

auto make_shape_for_mesh(const math::bbox& bounds, mesh_shape_kind kind) -> physics_compound_shape
{
    const math::vec3 size = bounds.get_dimensions();
    const float radius = std::max(size.x, size.z) * 0.5f;
    switch(kind)
    {
        case mesh_shape_kind::sphere:
        case mesh_shape_kind::icosphere:
        {
            physics_sphere_shape sphere;
            sphere.center = bounds.get_center();
            sphere.radius = std::max(radius, size.y * 0.5f);
            return {sphere};
        }
        case mesh_shape_kind::capsule:
        {
            physics_capsule_shape capsule;
            capsule.center = bounds.get_center();
            capsule.radius = radius;
            capsule.length = std::max(size.y - radius * 2.0f, 0.0f);
            return {capsule};
        }
        case mesh_shape_kind::cylinder:
        {
            physics_cylinder_shape cylinder;
            cylinder.center = bounds.get_center();
            cylinder.radius = radius;
            cylinder.length = size.y;
            return {cylinder};
        }
        default:
            return {make_box_for_bounds(bounds)};
    }
}

auto find_body_shape_problem(entt::handle entity) -> hpp::string_view
{
    const auto* body = entity ? entity.try_get<physics_component>() : nullptr;
    if(body == nullptr)
    {
        return {};
    }
    const auto& shapes = body->get_shapes();
    const bool has_collider = !std::all_of(shapes.begin(), shapes.end(), lacks_mesh);
    if(has_collider || entity.all_of<destructible_component>() || is_held_by_joint(entity))
    {
        return {};
    }
    return shapes.empty() ? "The body has no shape, so nothing collides with it."
                          : "The body's Mesh shape has no Mesh Asset, so nothing collides with it.";
}

} // namespace unravel
