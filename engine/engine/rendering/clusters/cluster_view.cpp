#include "cluster_view.h"
#include "cluster_packing.h"

#include <engine/rendering/camera.h>
#include <engine/rendering/material.h>

#include <graphics/device_caps.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{
namespace
{

/// The most steps half a size of a cluster_box has, the room it gets beside them, and what a float adds to its exponent.
constexpr float cluster_box_steps = 255.0f;
constexpr float cluster_box_room = 2.0f;
constexpr int cluster_float_bias = 127;

/// What @p culling_cam sees, @p height pixels high, wherever its projection is jittered to this frame: were it to follow the
/// jitter, a still view would count other clusters each frame, and with them pick another error allowance.
auto get_steady_frustum(const camera& culling_cam, float height) -> math::frustum
{
    if(culling_cam.is_frustum_locked() || !culling_cam.is_jittered())
    {
        return culling_cam.get_frustum();
    }
    // The jitter stays within a pixel to each side.
    const math::mat4& projection = culling_cam.get_projection().get_matrix();
    const float width = height * std::abs(projection[1][1] / projection[0][0]);
    return culling_cam.get_frustum_unjittered({2.0f / width, 2.0f / height});
}

/// How far what @p row makes of a position goes from what it makes of the middle of a box that reaches @p half_size to each side.
auto get_row_reach(const math::vec3& row, const math::vec3& half_size) -> float
{
    return math::dot(math::abs(row), half_size);
}

} // namespace

auto cluster_box::make(const math::bbox& box) -> cluster_box
{
    const math::vec3 center = box.get_center();
    const math::vec3 held = math::max(box.max - center, center - box.min);
    // The step is the least with which the largest and its room fit in a byte. Of 0 frexp would say that it is as large as 1.
    const float largest = math::max(std::max({held.x, held.y, held.z}), std::numeric_limits<float>::min());
    int exponent = 0;
    std::frexp(largest / (cluster_box_steps - cluster_box_room + 1.0f), &exponent);
    exponent = std::max(exponent, 1 - cluster_float_bias);
    cluster_box packed;
    packed.half_sizes = uint32_t(exponent + cluster_float_bias) << 24u;
    for(int axis = 0; axis < 3; ++axis)
    {
        packed.center[axis] = center[axis];
        const float steps = std::floor(std::ldexp(held[axis], -exponent)) + cluster_box_room;
        packed.half_sizes |= uint32_t(steps) << uint32_t(axis * 8);
    }
    return packed;
}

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

auto cluster_raster::get_clip_rows(const math::mat4& world) const -> std::array<math::vec4, 4>
{
    const math::mat4 rows = math::transpose(view_proj * world);
    return {rows[0], rows[1], rows[2], rows[3]};
}

cluster_triangle_test::cluster_triangle_test(const cluster_raster& raster,
                                             const math::mat4& world,
                                             const packed_cluster& cluster,
                                             float culled_winding)
    : size_(raster.size)
    , culled_winding_(culled_winding)
{
    const auto rows = raster.get_clip_rows(world);
    row_x_ = rows[0];
    row_y_ = rows[1];
    row_w_ = rows[3];
    slack_ = get_corner_slack(raster, cluster.get_box(), math::vec3(cluster_half_step * cluster.get_step()));
}

auto cluster_triangle_test::get_corner_slack(const cluster_raster& raster,
                                             const math::bbox& box,
                                             const math::vec3& position_error) const -> float
{
    const math::vec3 row_x(row_x_);
    const math::vec3 row_y(row_y_);
    const math::vec3 row_w(row_w_);
    const math::vec4 farthest(math::max(math::abs(box.min), math::abs(box.max)), 1.0f);
    const float rounded = cluster_place_rounding * std::max({math::dot(math::abs(row_x_), farthest),
                                                             math::dot(math::abs(row_y_), farthest),
                                                             math::dot(math::abs(row_w_), farthest)});
    const math::vec3 half_size = box.get_extents();
    const math::vec4 middle(box.get_center(), 1.0f);
    const float depth = math::dot(row_w_, middle);
    const float depth_error = get_row_reach(row_w, position_error);
    const float nearest = depth - get_row_reach(row_w, half_size) - depth_error - rounded;
    if(nearest <= 0.0f)
    {
        return -1.0f;
    }
    const math::vec2 clip = math::vec2(math::dot(row_x_, middle), math::dot(row_y_, middle)) / depth;
    // What moves a position by a little moves its place by this much of it, along each axis of the mesh. That is so at the
    // middle: elsewhere the place differs from the middle's by up to the spread, which the depth's error counts with.
    const math::vec3 moves_x = row_x - row_w * clip.x;
    const math::vec3 moves_y = row_y - row_w * clip.y;
    const math::vec2 spread = math::vec2(get_row_reach(moves_x, half_size), get_row_reach(moves_y, half_size)) / nearest;
    const math::vec2 outermost = math::abs(clip) + spread;
    const math::vec2 off = math::vec2(get_row_reach(moves_x, position_error), get_row_reach(moves_y, position_error)) +
                           depth_error * spread + rounded * (1.0f + outermost);
    const math::vec2 off_pixels = (off / nearest + cluster_pixel_rounding * (1.0f + outermost)) * size_ * 0.5f;
    return raster.slack + std::max(off_pixels.x, off_pixels.y);
}

auto cluster_triangle_test::place(const math::vec3& position) const -> math::vec2
{
    const math::vec4 placed(position, 1.0f);
    const math::vec2 clip = math::vec2(math::dot(row_x_, placed), math::dot(row_y_, placed)) / math::dot(row_w_, placed);
    return (clip * 0.5f + 0.5f) * size_;
}

auto cluster_triangle_test::shows(const math::vec2& a, const math::vec2& b, const math::vec2& c) const -> bool
{
    if(slack_ < 0.0f)
    {
        return true;
    }
    const std::array<math::vec2, 3> corners{a, b, c};
    const math::vec2 low = math::min(a, math::min(b, c));
    const math::vec2 high = math::max(a, math::max(b, c));
    // The pixels whose centers lie within the box around it.
    const math::vec2 first = math::max(math::ceil(low - slack_ - 0.5f), math::vec2(0.0f));
    const math::vec2 last = math::min(math::floor(high + slack_ - 0.5f), size_ - 1.0f);
    const math::vec2 across = last - first;
    if(std::min(across.x, across.y) < 0.0f)
    {
        return false;
    }
    const math::vec2 to_b = b - a;
    const math::vec2 to_c = c - a;
    const math::vec2 sides = high - low;
    const float area = to_b.x * to_c.y - to_b.y * to_c.x;
    // Corners that move by the slack change the area by the slack times the sides opposite of them, which add up to twice the box's.
    if(area * culled_winding_ > 2.0f * slack_ * (sides.x + sides.y + 2.0f * slack_))
    {
        return false;
    }
    if(std::max(across.x, across.y) > 1.0f)
    {
        return true;
    }
    // So few that each is tested: a triangle whose corners move by the slack covers no more than what lies within the slack of it.
    const math::vec2 center = first + 0.5f;
    math::vec4 inside(std::numeric_limits<float>::max());
    for(size_t corner = 0; corner < 3; ++corner)
    {
        const math::vec2 edge = (corners[(corner + 1) % 3] - corners[corner]) * (area < 0.0f ? -1.0f : 1.0f);
        const math::vec2 to_center = center - corners[corner];
        const float at_center = edge.x * to_center.y - edge.y * to_center.x + slack_ * (std::abs(edge.x) + std::abs(edge.y));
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

auto cluster_view::sees(const cluster_placed_box& box) const -> bool
{
    return std::none_of(planes.begin(),
                        planes.end(),
                        [&](const math::vec4& plane)
                        {
                            const math::vec3 normal(plane);
                            const float reach = math::abs(math::dot(normal, box.half_edges[0])) +
                                                math::abs(math::dot(normal, box.half_edges[1])) +
                                                math::abs(math::dot(normal, box.half_edges[2]));
                            return math::dot(normal, box.center) + plane.w > reach;
                        });
}

auto cluster_facing::make(const cluster_view& view, const math::mat4& world, cull_type cull) -> cluster_facing
{
    // The rows of the inverse, still to be divided by the determinant.
    const math::vec3 row_x = math::cross(math::vec3(world[1]), math::vec3(world[2]));
    const math::vec3 row_y = math::cross(math::vec3(world[2]), math::vec3(world[0]));
    const math::vec3 row_z = math::cross(math::vec3(world[0]), math::vec3(world[1]));
    const float determinant = math::dot(math::vec3(world[0]), row_x);
    // A matrix that flattens the mesh has no inverse: its triangles have no side.
    if(cull == cull_type::none || determinant == 0.0f)
    {
        return {};
    }
    // A mirrored draw culls the other winding to show the same side of the mesh.
    const bool shows_fronts = get_drawn_cull(cull, determinant < 0.0f) == cull_type::counter_clockwise;
    const math::vec3 from_origin = math::vec3(view.viewpoint) - math::vec3(world[3]) * view.viewpoint.w;
    const math::vec3 viewpoint = math::vec3(math::dot(row_x, from_origin), math::dot(row_y, from_origin), math::dot(row_z, from_origin)) / determinant;
    return {math::vec4(viewpoint, view.viewpoint.w) * (shows_fronts ? 1.0f : -1.0f)};
}

auto cluster_placement::make(const math::mat4& world, const math::vec3& origin) -> cluster_placement
{
    cluster_placement placement;
    placement.world = world;
    glm::set_position_relative(placement.world, origin);
    placement.scale = math::get_largest_stretch(world);
    return placement;
}

auto cluster_placement::place(const cluster_box& box) const -> cluster_placed_box
{
    const math::vec3 half_sizes = box.get_half_sizes();
    cluster_placed_box placed;
    placed.center = math::vec3(world * math::vec4(box.get_center(), 1.0f));
    for(int axis = 0; axis < 3; ++axis)
    {
        placed.half_edges[size_t(axis)] = math::vec3(world[axis]) * half_sizes[axis];
    }
    return placed;
}

} // namespace unravel
