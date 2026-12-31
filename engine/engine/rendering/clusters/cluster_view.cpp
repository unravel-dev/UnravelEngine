#include "cluster_view.h"

#include <engine/rendering/camera.h>
#include <engine/rendering/material.h>

#include <math/matrix_scale.hpp>

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace
{

/// What @p culling_cam sees, @p height pixels high, wherever its projection is jittered to this frame: were it to follow the
/// jitter, a still view would count other clusters each frame, and with them pick another error allowance.
auto get_steady_frustum(const camera& culling_cam, float height) -> math::frustum
{
    if(culling_cam.is_frustum_locked() || !culling_cam.is_jittered())
    {
        return culling_cam.get_frustum();
    }
    // The jitter stays within a pixel to each side.
    math::mat4 projection = culling_cam.get_projection_unjittered().get_matrix();
    const float width = height * std::abs(projection[1][1] / projection[0][0]);
    projection = math::scale(math::mat4(1.0f), math::vec3(1.0f / (1.0f + 2.0f / width), 1.0f / (1.0f + 2.0f / height), 1.0f)) * projection;
    return {culling_cam.get_view(), math::transform(projection)};
}

} // namespace

auto cluster_view::make(const camera& culling_cam, const math::vec3& origin, float height, float allowed_pixels) -> cluster_view
{
    const bool has_eye = culling_cam.get_projection_mode() == projection_mode::perspective;
    const math::vec4 viewpoint = has_eye ? math::vec4(culling_cam.get_position() - origin, 1.0f) : math::vec4(-culling_cam.z_unit_axis(), 0.0f);
    // Half the height is what the projection's vertical scale maps a unit to: at a distance of one with perspective,
    // anywhere without.
    const float vertical_scale = std::abs(culling_cam.get_projection_unjittered().get_matrix()[1][1]);
    return make(get_steady_frustum(culling_cam, height),
                origin,
                viewpoint,
                vertical_scale * 0.5f * height / allowed_pixels,
                has_eye ? culling_cam.get_near_clip() : 0.0f);
}

auto cluster_view::make(const math::frustum& frustum,
                        const math::vec3& origin,
                        const math::vec4& viewpoint,
                        float error_scale,
                        float near_distance) -> cluster_view
{
    cluster_view view;
    for(size_t i = 0; i < view.planes.size(); ++i)
    {
        const math::vec4& plane = frustum.planes[i].data;
        view.planes[i] = math::vec4(math::vec3(plane), plane.w + math::dot(math::vec3(plane), origin));
    }
    view.viewpoint = viewpoint;
    view.error_scale = error_scale;
    view.near_distance = near_distance;
    return view;
}

auto cluster_view::sees(const math::vec3& center, float radius) const -> bool
{
    return std::none_of(planes.begin(),
                        planes.end(),
                        [&](const math::vec4& plane)
                        {
                            return math::dot(math::vec3(plane), center) + plane.w > radius;
                        });
}

auto cluster_facing::make(const cluster_view& view, const math::mat4& world, cull_type cull) -> cluster_facing
{
    // A matrix that flattens the mesh has no inverse: its triangles have no side.
    const float determinant = math::get_linear_determinant(world);
    if(cull == cull_type::none || determinant == 0.0f)
    {
        return {};
    }
    // A mirrored draw culls the other winding to show the same side of the mesh.
    const bool shows_fronts = get_drawn_cull(cull, determinant < 0.0f) == cull_type::counter_clockwise;
    return {glm::affineInverse(world) * view.viewpoint * (shows_fronts ? 1.0f : -1.0f)};
}

auto cluster_placement::make(const math::mat4& world, const math::vec3& origin) -> cluster_placement
{
    cluster_placement placement;
    placement.world = world;
    placement.world[3] = math::vec4(math::vec3(world[3]) - origin, 1.0f);
    placement.scale = math::get_largest_stretch(world);
    return placement;
}

} // namespace unravel
