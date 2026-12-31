#include "cluster_view.h"
#include "cluster_packing.h"

#include <engine/rendering/camera.h>
#include <engine/rendering/material.h>

#include <graphics/device_caps.h>
#include <math/matrix_scale.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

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

auto get_culled_winding(cull_type cull) -> float
{
    if(cull == cull_type::none)
    {
        return 0.0f;
    }
    return cull == cull_type::counter_clockwise ? 1.0f : -1.0f;
}

auto cluster_raster::make(const math::mat4& view_proj, const math::vec2& size) -> cluster_raster
{
    return {view_proj, size, gfx::get_device_caps().max_corner_move};
}

auto cluster_raster::get_clip_rows(const math::mat4& world) const -> std::array<math::vec4, 3>
{
    const math::mat4 rows = math::transpose(view_proj * world);
    return {rows[0], rows[1], rows[3]};
}

cluster_triangle_test::cluster_triangle_test(const cluster_raster& raster,
                                             const math::mat4& world,
                                             const packed_cluster& cluster,
                                             float culled_winding)
    : size_(raster.size)
    , slack_(raster.slack)
    , culled_winding_(culled_winding)
{
    const auto rows = raster.get_clip_rows(world);
    row_x_ = rows[0];
    row_y_ = rows[1];
    row_w_ = rows[2];
    const math::vec3 farthest = cluster.get_farthest();
    const auto get_place_error = [&](const math::vec4& row)
    {
        return cluster_place_rounding * (math::dot(math::abs(math::vec3(row)), farthest) + std::abs(row.w));
    };
    position_error_ = math::vec3(cluster_half_step * cluster.get_step());
    place_error_ = std::max({get_place_error(row_x_), get_place_error(row_y_), get_place_error(row_w_)});
}

auto cluster_triangle_test::place(const math::vec3& position) const -> math::vec4
{
    const math::vec4 placed(position, 1.0f);
    const float depth = math::dot(row_w_, placed);
    const float nearest = depth - math::dot(math::abs(math::vec3(row_w_)), position_error_) - place_error_;
    if(nearest <= 0.0f)
    {
        return {0.0f, 0.0f, nearest, 0.0f};
    }
    const math::vec2 clip = math::vec2(math::dot(row_x_, placed), math::dot(row_y_, placed)) / depth;
    // What moves a position by a little moves its place by this much of it, along each axis of the mesh.
    const math::vec3 moves_x = math::abs(math::vec3(row_x_) - math::vec3(row_w_) * clip.x);
    const math::vec3 moves_y = math::abs(math::vec3(row_y_) - math::vec3(row_w_) * clip.y);
    const math::vec2 off = math::vec2(math::dot(moves_x, position_error_), math::dot(moves_y, position_error_)) +
                           place_error_ * (1.0f + math::abs(clip));
    const math::vec2 off_pixels = off * size_ * 0.5f / nearest;
    const math::vec2 pixels = (clip * 0.5f + 0.5f) * size_;
    return {pixels.x, pixels.y, nearest, std::max(off_pixels.x, off_pixels.y)};
}

auto cluster_triangle_test::shows(const math::vec4& a, const math::vec4& b, const math::vec4& c) const -> bool
{
    if(std::min({a.z, b.z, c.z}) <= 0.0f)
    {
        return true;
    }
    const std::array<math::vec2, 3> corners{math::vec2(a), math::vec2(b), math::vec2(c)};
    const math::vec2 low = math::min(corners[0], math::min(corners[1], corners[2]));
    const math::vec2 high = math::max(corners[0], math::max(corners[1], corners[2]));
    const math::vec2 sides = math::max(math::abs(low), math::abs(high));
    const float slack = slack_ + cluster_pixel_rounding * std::max(sides.x, sides.y) + std::max({a.w, b.w, c.w});

    const math::vec2 to_b = corners[1] - corners[0];
    const math::vec2 to_c = corners[2] - corners[0];
    const float area = to_b.x * to_c.y - to_b.y * to_c.x;
    const float area_slack =
        2.0f * slack * (std::abs(to_b.x) + std::abs(to_b.y) + std::abs(to_c.x) + std::abs(to_c.y) + 4.0f * slack);
    // The pixels whose centers lie within the box around it.
    const math::vec2 first = math::max(math::ceil(low - slack - 0.5f), math::vec2(0.0f));
    const math::vec2 last = math::min(math::floor(high + slack - 0.5f), size_ - 1.0f);
    if(area * culled_winding_ > area_slack || first.x > last.x || first.y > last.y)
    {
        return false;
    }
    if(last.x - first.x > 1.0f || last.y - first.y > 1.0f)
    {
        return true;
    }
    // So few that each is tested: a triangle whose corners move by the slack covers no more than what lies within the slack of it.
    const math::vec2 center = first + 0.5f;
    const math::vec2 across = last - first;
    math::vec4 inside(std::numeric_limits<float>::max());
    for(size_t corner = 0; corner < 3; ++corner)
    {
        const math::vec2 edge = (corners[(corner + 1) % 3] - corners[corner]) * (area < 0.0f ? -1.0f : 1.0f);
        const math::vec2 to_center = center - corners[corner];
        const float at_center = edge.x * to_center.y - edge.y * to_center.x + slack * (std::abs(edge.x) + std::abs(edge.y));
        const math::vec2 more = math::vec2(-edge.y, edge.x) * across;
        inside = math::min(inside, at_center + math::vec4(0.0f, more.x, more.y, more.x + more.y));
    }
    return std::max({inside.x, inside.y, inside.z, inside.w}) >= 0.0f;
}

auto cluster_view::make(const camera& culling_cam, const camera& cam, const usize32_t& size, float allowed_pixels) -> cluster_view
{
    // The origin camera::set_pass_view_proj draws around.
    const math::vec3 origin = cam.get_position();
    const auto height = float(size.height);
    const bool has_eye = culling_cam.get_projection_mode() == projection_mode::perspective;
    const math::vec4 viewpoint = has_eye ? math::vec4(culling_cam.get_position() - origin, 1.0f) : math::vec4(-culling_cam.z_unit_axis(), 0.0f);
    // Half the height is what the projection's vertical scale maps a unit to: at a distance of one with perspective,
    // anywhere without.
    const float vertical_scale = std::abs(culling_cam.get_projection_unjittered().get_matrix()[1][1]);
    return make(get_steady_frustum(culling_cam, height),
                origin,
                viewpoint,
                vertical_scale * 0.5f * height / allowed_pixels,
                has_eye ? culling_cam.get_near_clip() : 0.0f,
                cluster_raster::make(cam.get_view_projection_relative().get_matrix(), math::vec2(float(size.width), height)));
}

auto cluster_view::make(const math::frustum& frustum,
                        const math::vec3& origin,
                        const math::vec4& viewpoint,
                        float error_scale,
                        float near_distance,
                        const cluster_raster& raster) -> cluster_view
{
    cluster_view view;
    view.origin = origin;
    for(size_t i = 0; i < view.planes.size(); ++i)
    {
        const math::vec4& plane = frustum.planes[i].data;
        view.planes[i] = math::vec4(math::vec3(plane), plane.w + math::dot(math::vec3(plane), origin));
    }
    view.viewpoint = viewpoint;
    view.error_scale = error_scale;
    view.near_distance = near_distance;
    view.raster = raster;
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
