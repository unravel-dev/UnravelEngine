#include "cluster_view.h"

#include <engine/rendering/camera.h>

#include <math/matrix_scale.hpp>

#include <algorithm>
#include <cmath>

namespace unravel
{

auto cluster_view::make(const camera& culling_cam, const math::vec3& origin, float height, float allowed_pixels) -> cluster_view
{
    cluster_view view;
    const auto& planes = culling_cam.get_frustum().planes;
    for(size_t i = 0; i < view.planes.size(); ++i)
    {
        const math::vec4& plane = planes[i].data;
        view.planes[i] = math::vec4(math::vec3(plane), plane.w + math::dot(math::vec3(plane), origin));
    }
    view.eye = culling_cam.get_position() - origin;
    // Half the height is what the projection's vertical scale maps a unit to: at a distance of one with perspective,
    // anywhere without.
    const float vertical_scale = std::abs(culling_cam.get_projection_unjittered().get_matrix()[1][1]);
    view.error_scale = vertical_scale * 0.5f * height / allowed_pixels;
    view.near_distance = culling_cam.get_projection_mode() == projection_mode::perspective ? culling_cam.get_near_clip() : 0.0f;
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

auto cluster_placement::make(const math::mat4& world, const math::vec3& origin) -> cluster_placement
{
    cluster_placement placement;
    placement.world = world;
    placement.world[3] = math::vec4(math::vec3(world[3]) - origin, 1.0f);
    placement.scale = math::get_largest_stretch(world);
    return placement;
}

} // namespace unravel
