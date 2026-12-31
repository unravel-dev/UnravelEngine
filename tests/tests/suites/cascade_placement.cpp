/*
 * Validation suite for the placement of a directional light's cascades (shadow::place_cascades).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "cascade placement"
 *
 * What it pins:
 *   - a cascade's size, texel and slice end depend only on the settings and the lens: they are the same wherever the
 *     camera is and whichever way it or the sun faces, so shadow edges hold still while the camera moves or turns;
 *   - stabilized crops sit on steps of get_cascade_snap_texels() texels of absolute light space and their depth centres on
 *     the depth grid, for any origin;
 *   - a caster's dither, counted from its cascade's dither origin, falls on the same texels of the world wherever a
 *     stabilized crop and the origin move;
 *   - every point of the view up to the Shadow Distance lies in the usable part of some crop (the part the lighting
 *     shaders take receivers from), for lenses, camera directions, sun directions and split sets; before the last
 *     cascade's fade the depth ranges miss none where the slice spheres miss none, and about as many where a wide lens
 *     under a low sun spans more depth than either can hold;
 *   - each cascade before the last reaches at least its guaranteed depth, their sections chain from the Near Plane,
 *     and the last one is placed over the whole view;
 *   - the splits (Split 1 to 3) end the slices in order between the Near Plane and the Shadow Distance, a light with
 *     fewer cascades reads the first of them, and the cascades before the last keep their slice spheres' sizes while
 *     the last one holds the whole view's sphere with its margin;
 *   - the first cascade holds the nearest part of the view whichever way the camera and the sun face;
 *   - a camera that moves 2 cm or turns 0.02 degrees moves no crop by more than 25 cm, near the ground, raised over it
 *     or high above it;
 *   - a nearer first split gives the points near a camera close to the ground smaller texels;
 *   - the Fade Distance's fade start and the practical split a light saved with a split distribution turns into.
 */

#include "../tests.h"

#include <engine/rendering/cascade_placement.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;
using namespace unravel::shadow;

namespace
{

struct placement_vec3
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

auto dot(const placement_vec3& a, const placement_vec3& b) -> double
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

auto cross(const placement_vec3& a, const placement_vec3& b) -> placement_vec3
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

auto normalize(const placement_vec3& v) -> placement_vec3
{
    const double length = std::sqrt(dot(v, v));
    return {v.x / length, v.y / length, v.z / length};
}

auto to_radians(double degrees) -> double
{
    return degrees * 3.14159265358979323846 / 180.0;
}

/// Direction for a yaw about +y and a pitch up from the horizon, in degrees.
auto direction_from(double yaw_degrees, double pitch_degrees) -> placement_vec3
{
    const double yaw = to_radians(yaw_degrees);
    const double pitch = to_radians(pitch_degrees);
    return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
}

/// A camera and a sun: where the camera sits (from the cascades' origin) and faces, and the way the sunlight travels.
struct placement_view
{
    double yaw = 0.0;
    double pitch = 0.0;
    placement_vec3 position{};
    /// The sun's direction: the light travels from it, down at @p sun_elevation degrees.
    double sun_azimuth = 30.0;
    double sun_elevation = 45.0;
};

/// The light's axes as the shadow pass builds them (bx::mtxLookAt along the light's direction).
void get_light_axes(const placement_view& view, placement_vec3 axes[3])
{
    const placement_vec3 toward_sun = direction_from(view.sun_azimuth, view.sun_elevation);
    const placement_vec3 travel{-toward_sun.x, -toward_sun.y, -toward_sun.z};
    placement_vec3 up{0.0, 1.0, 0.0};
    if(std::abs(dot(travel, up)) > 0.99)
    {
        up = {0.0, 0.0, 1.0};
    }
    axes[0] = normalize(cross(up, travel));
    axes[1] = cross(travel, axes[0]);
    axes[2] = travel;
}

/// The camera's axes in world axes: right, up, forward.
void get_camera_axes(const placement_view& view, placement_vec3 axes[3])
{
    const placement_vec3 forward = direction_from(view.yaw, view.pitch);
    axes[0] = normalize(cross({0.0, 1.0, 0.0}, forward));
    axes[1] = cross(forward, axes[0]);
    axes[2] = forward;
}

/// Camera space to light space for @p view, bx layout: the camera's axes and position in the light's axes.
void make_camera_to_light(const placement_view& view, float out[16])
{
    placement_vec3 light[3];
    get_light_axes(view, light);
    placement_vec3 camera[3];
    get_camera_axes(view, camera);
    const placement_vec3 rows[4] = {camera[0], camera[1], camera[2], view.position};
    for(int row = 0; row < 4; ++row)
    {
        for(int column = 0; column < 3; ++column)
        {
            out[row * 4 + column] = float(dot(rows[row], light[column]));
        }
        out[row * 4 + 3] = row == 3 ? 1.0f : 0.0f;
    }
}

/// Where cascades 0, 1 and 2 end (Split 1 to 3), in metres.
struct placement_splits
{
    float ends[max_cascade_count - 1] = {10.9f, 25.1f, 58.5f};
};

/// The light's default splits, splits near the camera and splits spread over the Shadow Distance.
const placement_splits placement_split_sets[] = {{{10.9f, 25.1f, 58.5f}}, {{3.0f, 8.0f, 20.0f}}, {{30.0f, 80.0f, 150.0f}}};

auto make_input(const placement_view& view, const placement_splits& splits = {}) -> cascade_placement_input
{
    cascade_placement_input input;
    std::copy(std::begin(splits.ends), std::end(splits.ends), std::begin(input.split_ends));
    make_camera_to_light(view, input.camera_to_light);
    return input;
}

auto describe_splits(const placement_splits& splits) -> std::string
{
    return "splits " + std::to_string(splits.ends[0]) + " / " + std::to_string(splits.ends[1]) + " / " +
           std::to_string(splits.ends[2]);
}

/// Views spread over camera directions, pitches, sun directions and places inside an origin cell.
auto make_view_sweep() -> std::vector<placement_view>
{
    std::vector<placement_view> views;
    std::uint32_t index = 0;
    for(double yaw = 0.0; yaw < 360.0; yaw += 30.0)
    {
        for(const double pitch : {-89.0, -55.0, -30.0, -10.0, 0.0, 20.0, 60.0})
        {
            for(const double sun_elevation : {5.0, 25.0, 45.0, 70.0, 90.0})
            {
                for(const double sun_azimuth : {0.0, 75.0, 200.0})
                {
                    placement_view view;
                    view.yaw = yaw;
                    view.pitch = pitch;
                    view.sun_azimuth = sun_azimuth;
                    view.sun_elevation = sun_elevation;
                    // Places spread over an origin cell (64 m), the same for every run.
                    ++index;
                    view.position = {double(index * 37 % 64) - 32.0, double(index * 11 % 40), double(index * 53 % 64) - 32.0};
                    views.push_back(view);
                }
            }
        }
    }
    return views;
}

/// Whether light-space point @p point lies in the usable part of @p crop: the lighting shaders' rule, map
/// coordinates inside [band, 1 - band].
auto is_in_usable_crop(const cascade_crop& crop, const placement_vec3& point) -> bool
{
    const double limit = 1.0 - 2.0 * double(cascade_edge_band);
    const double x = point.x * double(crop.scale) + double(crop.offset[0]);
    const double y = point.y * double(crop.scale) + double(crop.offset[1]);
    return std::abs(x) < limit && std::abs(y) < limit;
}

auto to_light_space(const float* camera_to_light, const placement_vec3& point) -> placement_vec3
{
    const auto axis = [&](int column)
    {
        return point.x * double(camera_to_light[column]) + point.y * double(camera_to_light[4 + column]) +
               point.z * double(camera_to_light[8 + column]) + double(camera_to_light[12 + column]);
    };
    return {axis(0), axis(1), axis(2)};
}

/// Points of the view in camera space, from the Near Plane to the Shadow Distance, edges included.
auto make_view_points(const cascade_placement_input& input) -> std::vector<placement_vec3>
{
    std::vector<placement_vec3> points;
    const double half_height = std::tan(to_radians(double(input.fov_y_degrees) * 0.5));
    const double half_width = half_height * double(input.aspect);
    const double near_depth = double(input.near_plane);
    const double far_depth = double(input.far_plane);
    constexpr int depth_steps = 28;
    constexpr int side_steps = 7;
    for(int depth_index = 0; depth_index <= depth_steps; ++depth_index)
    {
        // Denser near the camera, where the cascades are small.
        const double share = double(depth_index) / double(depth_steps);
        const double depth = near_depth * std::pow(far_depth / near_depth, share);
        for(int u = 0; u < side_steps; ++u)
        {
            for(int v = 0; v < side_steps; ++v)
            {
                const double across = -1.0 + 2.0 * double(u) / double(side_steps - 1);
                const double down = -1.0 + 2.0 * double(v) / double(side_steps - 1);
                points.push_back({across * half_width * depth, down * half_height * depth, depth});
            }
        }
    }
    return points;
}

/// Bounding sphere radius of the view section [near_depth, far_depth] about its corners' average, for the lens of
/// @p input: the size of a cascade before the last.
auto get_slice_radius(const cascade_placement_input& input, double near_depth, double far_depth) -> double
{
    const double half_height = std::tan(to_radians(double(input.fov_y_degrees) * 0.5));
    const double half_width = half_height * double(input.aspect);
    const double half_depth = 0.5 * (far_depth - near_depth);
    return std::sqrt((half_width * half_width + half_height * half_height) * far_depth * far_depth +
                     half_depth * half_depth);
}

auto round_up_to_sixteenth(double value) -> double
{
    return std::ceil(value * 16.0) / 16.0;
}

void test_sizes_hold_for_every_view()
{
    std::printf("test_sizes_hold_for_every_view\n");
    const auto views = make_view_sweep();
    for(const auto& splits : placement_split_sets)
    {
        for(std::uint32_t count = 1; count <= max_cascade_count; ++count)
        {
            auto first_input = make_input(views.front(), splits);
            first_input.cascade_count = count;
            const auto first = place_cascades(first_input);
            check_eq(first.count, count, "every cascade asked for is placed");
            std::size_t differing = 0;
            for(const auto& view : views)
            {
                auto input = make_input(view, splits);
                input.cascade_count = count;
                input.origin_light[0] = double(view.position.x) * 1000.0;
                const auto placement = place_cascades(input);
                for(std::uint32_t index = 0; index < count; ++index)
                {
                    const auto& a = first.crops[index];
                    const auto& b = placement.crops[index];
                    const bool same = a.half_size == b.half_size && a.scale == b.scale &&
                                      a.texel_world == b.texel_world && a.split_far == b.split_far &&
                                      a.guaranteed_reach == b.guaranteed_reach;
                    differing += same ? 0u : 1u;
                }
            }
            check(differing == 0,
                  describe_splits(splits) + ", " + std::to_string(count) +
                      " cascades: sizes, texels and slice ends are the same for every view (" +
                      std::to_string(differing) + " differ)");
            for(std::uint32_t index = 1; index < count; ++index)
            {
                check(first.crops[index].half_size >= first.crops[index - 1].half_size,
                      "each cascade is at least as large as the one before it");
            }
        }
    }
}

void test_crops_sit_on_absolute_grids()
{
    std::printf("test_crops_sit_on_absolute_grids\n");
    const auto views = make_view_sweep();
    double worst_texel = 0.0;
    double worst_depth = 0.0;
    for(std::size_t index = 0; index < views.size(); index += 3)
    {
        auto input = make_input(views[index]);
        // Origins far out and off any grid.
        input.origin_light[0] = 12345.678 + double(index) * 0.37;
        input.origin_light[1] = -7031.25 - double(index) * 0.11;
        input.origin_light[2] = 333.3 + double(index) * 0.29;
        const auto placement = place_cascades(input);
        const double half_map = double(input.map_size) * 0.5;
        const double depth_step = double(input.far_plane) * double(cascade_depth_snap_fraction);
        for(std::uint32_t cascade = 0; cascade < placement.count; ++cascade)
        {
            const auto& crop = placement.crops[cascade];
            const double snap_texels = double(get_cascade_snap_texels(input.map_size, cascade + 1 == placement.count));
            for(int axis = 0; axis < 2; ++axis)
            {
                // In steps of get_cascade_snap_texels(): a step counts as one here.
                const double steps = (double(crop.offset[axis]) - double(crop.scale) * input.origin_light[axis]) *
                                     half_map / snap_texels;
                worst_texel = std::max(worst_texel, std::abs(steps - std::round(steps)) * snap_texels);
            }
            const double steps = (double(crop.depth_center) + input.origin_light[2]) / depth_step;
            worst_depth = std::max(worst_depth, std::abs(steps - std::round(steps)));
        }
    }
    check(worst_texel < 0.01,
          "crops sit on their steps of whole texels of absolute light space (worst " +
              std::to_string(worst_texel) + " texel)");
    check(worst_depth < 0.001, "depth centres sit on the depth grid (worst " + std::to_string(worst_depth) + " step)");
}

void test_nesting_lies_in_the_crop()
{
    std::printf("test_nesting_lies_in_the_crop\n");
    constexpr double tolerance = 1e-4;
    const auto views = make_view_sweep();
    double worst_outside = -1.0;
    std::uint32_t crop_moves = 0;
    std::uint32_t nesting_moves = 0;
    for(const std::uint32_t map_size : {512u, 1024u, 2048u, 4096u})
    {
        auto input = make_input(views[views.size() / 2]);
        input.map_size = map_size;
        input.origin_light[0] = 512.3;
        cascade_crop last_crop;
        cascade_nesting last_nesting;
        // A camera that walks across the light: 2 cm at a time over 40 m.
        for(int index = 0; index < 2000; ++index)
        {
            input.camera_to_light[12] = float(index) * 0.02f;
            input.camera_to_light[13] = float(index) * -0.013f;
            const auto crop = place_cascades(input).crops[1];
            const auto nesting = get_cascade_nesting(crop, input);
            for(int axis = 0; axis < 2; ++axis)
            {
                const double shift = std::abs(double(nesting.offset[axis]) - double(crop.offset[axis]));
                // How far it reaches past the crop less the lighting's band.
                worst_outside = std::max(worst_outside, shift + 2.0 * double(cascade_edge_band) - double(nesting.margin));
            }
            if(index != 0)
            {
                crop_moves += crop.offset[0] != last_crop.offset[0] ? 1u : 0u;
                nesting_moves += nesting.offset[0] != last_nesting.offset[0] ? 1u : 0u;
            }
            last_crop = crop;
            last_nesting = nesting;
        }
    }
    check(worst_outside < tolerance,
          "the nesting part lies in the crop less the edge band (worst " + std::to_string(worst_outside) + ")");
    check(nesting_moves > 0u && nesting_moves * 3u < crop_moves,
          "the nesting part moves less often than the crop (" + std::to_string(nesting_moves) + " of " +
              std::to_string(crop_moves) + ")");
    auto unsteady = make_input(views[views.size() / 2]);
    unsteady.stabilize = false;
    const auto crop = place_cascades(unsteady).crops[1];
    const auto nesting = get_cascade_nesting(crop, unsteady);
    check(nesting.offset[0] == crop.offset[0] && nesting.offset[1] == crop.offset[1] && nesting.margin == 2.0f * cascade_edge_band,
          "that of a crop that is not stabilized is all of it but the edge band");
}

/// A map pixel: its column, and its row counted down the map.
struct map_pixel
{
    long long column = 0;
    long long row = 0;
};

/// The map pixel a rasterizer gives absolute light-space point @p x, @p y under @p crop: the rows run down the map,
/// against light-space y.
auto get_map_pixel(const cascade_crop& crop, const double origin_light[3], std::uint32_t map_size, double x, double y)
    -> map_pixel
{
    const double half_map = double(map_size) * 0.5;
    const double clip_x = double(crop.scale) * (x - origin_light[0]) + double(crop.offset[0]);
    const double clip_y = double(crop.scale) * (y - origin_light[1]) + double(crop.offset[1]);
    return {static_cast<long long>(std::floor((clip_x + 1.0) * half_map)),
            static_cast<long long>(std::floor((1.0 - clip_y) * half_map))};
}

/// The cell of the dither pattern viewIgn16x16 (shaderlib.sh) reads at @p pixel counted from @p origin, as x + 16 y.
auto get_dither_cell(const map_pixel& pixel, const cascade_dither_origin& origin) -> std::uint32_t
{
    // As the shader: the pixel's centre less the origin, one period added, truncated and wrapped.
    const auto wrap = [](long long coordinate, float start)
    {
        return std::uint32_t(double(coordinate) + 0.5 - double(start) + double(cascade_dither_period)) &
               (cascade_dither_period - 1);
    };
    return wrap(pixel.column, origin.x) + cascade_dither_period * wrap(pixel.row, origin.y);
}

void test_dither_keeps_to_the_world()
{
    std::printf("test_dither_keeps_to_the_world\n");
    const std::uint32_t map_size = 2048;
    const double half_map = double(map_size) * 0.5;
    const double half_size = 12.5;
    const double texel = 2.0 * half_size / double(map_size);
    // Two origins a few grid steps apart, off the texel grid, and crops on whole texels around the same place.
    const double origins[2][3] = {{12345.678, -7031.25, 333.3}, {12345.678 + 38.4, -7031.25 - 51.2, 333.3}};
    const double centers[3][2] = {{12350.0, -7030.0}, {12350.0 + 3.0 * texel, -7030.0 - 5.0 * texel}, {12351.3, -7029.1}};
    const double first_x = std::floor(12350.0 / texel) * texel;
    const double first_y = std::floor(-7030.0 / texel) * texel;

    std::vector<std::uint32_t> world_cells;
    std::vector<std::uint32_t> pixel_cells;
    std::size_t checked = 0;
    std::size_t moved_off_the_world = 0;
    std::size_t moved_pixels = 0;
    for(const auto& origin : origins)
    {
        for(const auto& center : centers)
        {
            cascade_crop crop;
            crop.half_size = float(half_size);
            crop.scale = float(1.0 / half_size);
            for(int axis = 0; axis < 2; ++axis)
            {
                // On the grid of absolute light space, as a stabilized placement snaps it.
                const double origin_offset = double(crop.scale) * origin[axis];
                const double offset = -double(crop.scale) * (center[axis] - origin[axis]);
                crop.offset[axis] = float(std::round((offset - origin_offset) * half_map) / half_map + origin_offset);
            }
            const auto dither_origin = get_cascade_dither_origin(crop, origin, map_size);
            const bool is_first = world_cells.empty();
            std::size_t point = 0;
            for(int row = -20; row <= 20; ++row)
            {
                for(int column = -20; column <= 20; ++column, ++point)
                {
                    // Inside a texel of the world, clear of its edges.
                    const double x = first_x + (double(column) + 0.37) * texel;
                    const double y = first_y + (double(row) + 0.61) * texel;
                    const auto pixel = get_map_pixel(crop, origin, map_size, x, y);
                    const std::uint32_t world_cell = get_dither_cell(pixel, dither_origin);
                    const std::uint32_t pixel_cell = get_dither_cell(pixel, cascade_dither_origin{});
                    if(is_first)
                    {
                        world_cells.push_back(world_cell);
                        pixel_cells.push_back(pixel_cell);
                        continue;
                    }
                    ++checked;
                    moved_off_the_world += world_cell != world_cells[point] ? 1 : 0;
                    moved_pixels += pixel_cell != pixel_cells[point] ? 1 : 0;
                }
            }
        }
    }
    check(checked > 0 && moved_pixels > 0,
          "the crops put the same texels of the world on other pixels of the map (" + std::to_string(moved_pixels) +
              " of " + std::to_string(checked) + ")");
    check(moved_off_the_world == 0,
          "counted from each crop's dither origin, every texel of the world keeps its cell of the dither (" +
              std::to_string(moved_off_the_world) + " of " + std::to_string(checked) + " moved)");
}

/// Points of a view the crops miss: in light-space x and y, or, before the last cascade's fade, in every crop's depth
/// range though some crop holds them across the map.
struct coverage_misses
{
    std::size_t across = 0;
    std::size_t depth = 0;
};

/// Counts the points of @p input's view that @p count crops (@p crops) miss, by the lighting shaders' rule: a receiver
/// takes the first crop that holds it across the map and in depth.
void count_view_misses(const cascade_placement_input& input,
                       const cascade_crop* crops,
                       std::uint32_t count,
                       coverage_misses& misses)
{
    // Past the fade start the last cascade's shadow fades out, so a receiver there may fall outside the depth range.
    const double fade_start = double(input.far_plane) * double(input.fade_start);
    for(const auto& point : make_view_points(input))
    {
        const auto light_point = to_light_space(input.camera_to_light, point);
        bool across = false;
        bool covered = false;
        for(std::uint32_t cascade = 0; cascade < count && !covered; ++cascade)
        {
            const auto& crop = crops[cascade];
            const bool in_crop = is_in_usable_crop(crop, light_point);
            const bool in_depth = std::abs(light_point.z - double(crop.depth_center)) < double(input.far_plane);
            across = across || in_crop;
            covered = in_crop && (in_depth || point.z > fade_start);
        }
        misses.across += across ? 0u : 1u;
        misses.depth += (across && !covered) ? 1u : 0u;
    }
}

/// The crops before placement for @p input: each slice of the practical splits in the bounding sphere of its corners
/// about their average, centred on their bounds across the map and on their average in depth. The reference the
/// placed crops are held to where both share a limit (the +-Shadow Distance depth range).
auto make_slice_sphere_crops(const cascade_placement_input& input, cascade_crop* crops) -> std::uint32_t
{
    const auto placement = place_cascades(input);
    const double half_height = std::tan(to_radians(double(input.fov_y_degrees) * 0.5));
    const double half_width = half_height * double(input.aspect);
    double slice_near = double(input.near_plane);
    for(std::uint32_t index = 0; index < placement.count; ++index)
    {
        const double slice_far = double(placement.crops[index].split_far);
        placement_vec3 corners[8];
        placement_vec3 average{};
        int corner = 0;
        for(const double depth : {slice_near, slice_far})
        {
            for(const double side_x : {-1.0, 1.0})
            {
                for(const double side_y : {-1.0, 1.0})
                {
                    corners[corner] = to_light_space(input.camera_to_light,
                                                     {side_x * half_width * depth, side_y * half_height * depth, depth});
                    average = {average.x + corners[corner].x / 8.0, average.y + corners[corner].y / 8.0,
                               average.z + corners[corner].z / 8.0};
                    ++corner;
                }
            }
        }
        double radius = 0.0;
        placement_vec3 low{1e30, 1e30, 1e30};
        placement_vec3 high{-1e30, -1e30, -1e30};
        for(const auto& c : corners)
        {
            const placement_vec3 d{c.x - average.x, c.y - average.y, c.z - average.z};
            radius = std::max(radius, std::sqrt(dot(d, d)));
            low = {std::min(low.x, c.x), std::min(low.y, c.y), std::min(low.z, c.z)};
            high = {std::max(high.x, c.x), std::max(high.y, c.y), std::max(high.z, c.z)};
        }
        auto& crop = crops[index];
        crop.half_size = float(round_up_to_sixteenth(radius));
        crop.scale = 1.0f / crop.half_size;
        crop.offset[0] = float(-double(crop.scale) * 0.5 * (low.x + high.x));
        crop.offset[1] = float(-double(crop.scale) * 0.5 * (low.y + high.y));
        // Snapped to the depth grid as stabilized crops are (the origin at zero).
        const double depth_step = double(input.far_plane) * double(cascade_depth_snap_fraction);
        crop.depth_center = float(std::round(average.z / depth_step) * depth_step);
        slice_near = slice_far;
    }
    return placement.count;
}

/// Points of every view in @p views the placed crops miss, for one lens and split set, and in @p reference
/// what the slice-sphere crops miss in depth; @p reach_misses counts the cascades that stopped short of their
/// guaranteed reach, and @p chain_breaks the sections that do not start where the one before them ended.
auto count_holes(const std::vector<placement_view>& views,
                 const placement_splits& splits,
                 float fov_y_degrees,
                 float aspect,
                 std::uint32_t count,
                 coverage_misses& reference,
                 std::size_t& reach_misses,
                 std::size_t& chain_breaks) -> coverage_misses
{
    coverage_misses misses;
    for(const auto& view : views)
    {
        auto input = make_input(view, splits);
        input.fov_y_degrees = fov_y_degrees;
        input.aspect = aspect;
        input.cascade_count = count;
        const auto placement = place_cascades(input);
        count_view_misses(input, placement.crops, placement.count, misses);
        cascade_crop slice_crops[max_cascade_count];
        const auto slice_count = make_slice_sphere_crops(input, slice_crops);
        count_view_misses(input, slice_crops, slice_count, reference);

        float previous_end = input.near_plane;
        for(std::uint32_t cascade = 0; cascade + 1 < placement.count; ++cascade)
        {
            const auto& crop = placement.crops[cascade];
            if(crop.section_far < crop.guaranteed_reach * (1.0f - 1e-5f))
            {
                ++reach_misses;
            }
            if(std::abs(crop.section_near - std::min(previous_end, input.far_plane)) > 1e-4f * input.far_plane)
            {
                ++chain_breaks;
            }
            previous_end = crop.section_far;
        }
        const auto& last = placement.crops[placement.count - 1];
        if(last.section_near != input.near_plane || last.section_far != input.far_plane)
        {
            ++chain_breaks;
        }
    }
    return misses;
}

/// Checks one lens and split set: nothing missed across the map, no more depth misses than the slice-sphere
/// crops have, every reach met and the sections chained.
void check_coverage(const std::vector<placement_view>& views,
                    const placement_splits& splits,
                    float fov_y_degrees,
                    float aspect,
                    std::uint32_t count)
{
    coverage_misses reference;
    std::size_t reach_misses = 0;
    std::size_t chain_breaks = 0;
    const auto misses =
        count_holes(views, splits, fov_y_degrees, aspect, count, reference, reach_misses, chain_breaks);
    const std::string label = "fov " + std::to_string(int(fov_y_degrees)) + ", aspect " + std::to_string(aspect) +
                              ", " + describe_splits(splits) + ", " + std::to_string(count) + " cascades";
    std::printf("  %s: %zu missed across, %zu in depth (slice spheres: %zu across, %zu in depth)\n",
                label.c_str(),
                misses.across,
                misses.depth,
                reference.across,
                reference.depth);
    check(misses.across == 0,
          label + ": every point of the view lies in a crop across the map (" + std::to_string(misses.across) + " missed)");
    // A wide lens under a low sun spans more depth than +-Shadow Distance in both: the placed crops may miss a few
    // more there, never where the slice spheres miss none.
    const bool depth_as_good = reference.depth == 0 ? misses.depth == 0
                                                    : double(misses.depth) <= double(reference.depth) * 1.05;
    check(depth_as_good,
          label + ": the depth ranges miss about as few points as the slice spheres' (" + std::to_string(misses.depth) +
              " against " + std::to_string(reference.depth) + ")");
    check(reach_misses == 0, label + ": every cascade reaches its guaranteed depth");
    check(chain_breaks == 0,
          label + ": the sections before the last chain from the Near Plane and the last one holds the whole view");
}

void test_every_view_point_is_covered()
{
    std::printf("test_every_view_point_is_covered\n");
    const auto views = make_view_sweep();
    struct placement_lens
    {
        float fov_y_degrees;
        float aspect;
    };
    // Wide screens, a phone held upright and a wide field of view.
    const placement_lens lenses[] = {{60.0f, 16.0f / 9.0f}, {45.0f, 21.0f / 9.0f}, {70.0f, 9.0f / 19.5f}, {90.0f, 4.0f / 3.0f}};
    for(const auto& lens : lenses)
    {
        check_coverage(views, {}, lens.fov_y_degrees, lens.aspect, max_cascade_count);
    }
    // The other split sets under the common lenses: under a 90 degree lens and a low sun, splits spread to 150 m give
    // inner sections deeper than the depth range holds.
    for(const auto& splits : placement_split_sets)
    {
        for(std::size_t lens = 0; lens < 3; ++lens)
        {
            check_coverage(views, splits, lenses[lens].fov_y_degrees, lenses[lens].aspect, max_cascade_count);
        }
    }
    for(std::uint32_t count = 1; count < max_cascade_count; ++count)
    {
        check_coverage(views, {}, 60.0f, 16.0f / 9.0f, count);
    }
}

void test_cascades_keep_slice_spheres()
{
    std::printf("test_cascades_keep_slice_spheres\n");
    for(const auto& splits : placement_split_sets)
    {
        const auto input = make_input({}, splits);
        const auto placement = place_cascades(input);
        double slice_near = double(input.near_plane);
        for(std::uint32_t index = 0; index + 1 < placement.count; ++index)
        {
            const auto& crop = placement.crops[index];
            const double expected = round_up_to_sixteenth(get_slice_radius(input, slice_near, double(crop.split_far)));
            check_near(crop.half_size,
                       float(expected),
                       1e-4f,
                       describe_splits(splits) + ": cascade " + std::to_string(index) + " keeps its slice sphere's size");
            slice_near = double(crop.split_far);
        }
        const auto& last = placement.crops[placement.count - 1];
        const double view_sphere =
            round_up_to_sixteenth(get_slice_radius(input, double(input.near_plane), double(input.far_plane)));
        const double growth = double(last.half_size) / view_sphere;
        check(growth >= 1.0 && growth < 1.04,
              describe_splits(splits) + ": the last cascade holds the whole view's sphere with its margin (" +
                  std::to_string(growth) + " times that sphere)");
        check_near(last.split_far, input.far_plane, 1e-3f, "the last slice ends at the Shadow Distance");
    }
}

void test_splits_end_the_slices()
{
    std::printf("test_splits_end_the_slices\n");
    // Each split ends its cascade's slice.
    {
        const placement_splits splits{{4.0f, 12.0f, 90.0f}};
        const auto placement = place_cascades(make_input({}, splits));
        check_eq(placement.count, max_cascade_count, "four cascades are placed");
        for(std::uint32_t index = 0; index + 1 < placement.count; ++index)
        {
            check_near(placement.crops[index].split_far,
                       splits.ends[index],
                       1e-5f,
                       "cascade " + std::to_string(index) + " ends at its split");
        }
    }
    // A light with fewer cascades reads the first splits; the last cascade ends at the Shadow Distance.
    {
        auto input = make_input({}, {{4.0f, 12.0f, 90.0f}});
        input.cascade_count = 2;
        const auto placement = place_cascades(input);
        check_eq(placement.count, std::uint32_t(2), "two cascades are placed");
        check_near(placement.crops[0].split_far, 4.0f, 1e-5f, "the first of two cascades ends at Split 1");
        check_near(placement.crops[1].split_far, input.far_plane, 1e-5f, "the second of two ends at the Shadow Distance");
    }
    // Splits out of order, past the Shadow Distance, before the Near Plane or not a number keep the slices in order.
    {
        auto input = make_input({}, {{50.0f, 20.0f, 500.0f}});
        input.far_plane = 200.0f;
        const auto placement = place_cascades(input);
        check_near(placement.crops[0].split_far, 50.0f, 1e-5f, "Split 1 ends the first slice");
        check_near(placement.crops[1].split_far, 50.0f, 1e-5f, "a split before the one ahead of it ends an empty slice");
        check_near(placement.crops[2].split_far, 200.0f, 1e-5f, "a split past the Shadow Distance ends at it");

        auto odd = make_input({}, {{-3.0f, std::nanf(""), 30.0f}});
        const auto odd_placement = place_cascades(odd);
        check_near(odd_placement.crops[0].split_far, odd.near_plane, 1e-5f, "a split before the Near Plane ends at it");
        check_near(odd_placement.crops[1].split_far,
                   odd.near_plane,
                   1e-5f,
                   "a split that is not a number ends where its slice starts");
        check_near(odd_placement.crops[2].split_far, 30.0f, 1e-5f, "the next split still ends its slice");
        bool sizes_are_numbers = true;
        for(std::uint32_t index = 0; index < odd_placement.count; ++index)
        {
            const auto& crop = odd_placement.crops[index];
            sizes_are_numbers = sizes_are_numbers && std::isfinite(crop.half_size) && crop.half_size > 0.0f &&
                                std::isfinite(crop.offset[0]) && std::isfinite(crop.offset[1]);
        }
        check(sizes_are_numbers, "odd splits still give every crop a size and a place");
    }
}

void test_nearer_split_sharpens_near_ground()
{
    std::printf("test_nearer_split_sharpens_near_ground\n");
    // A third-person camera 3 m up, looking 10 degrees down, the sun 45 degrees up.
    double worst_gain = 0.0;
    bool every_view_gains = true;
    const placement_splits splits[2] = {{{10.9f, 25.1f, 58.5f}}, {{5.0f, 25.1f, 58.5f}}};
    for(double yaw = 0.0; yaw < 360.0; yaw += 15.0)
    {
        placement_view view;
        view.yaw = yaw;
        view.pitch = -10.0;
        view.position = {0.0, 3.0, 0.0};
        double texels[2] = {};
        for(int which = 0; which < 2; ++which)
        {
            const auto input = make_input(view, splits[which]);
            const auto placement = place_cascades(input);
            // The texel of the cascade that answers a point 4 m ahead on the view axis.
            const auto point = to_light_space(input.camera_to_light, {0.0, 0.0, 4.0});
            for(std::uint32_t cascade = 0; cascade < placement.count; ++cascade)
            {
                if(is_in_usable_crop(placement.crops[cascade], point))
                {
                    texels[which] = double(placement.crops[cascade].texel_world);
                    break;
                }
            }
        }
        every_view_gains = every_view_gains && texels[1] > 0.0 && texels[1] < texels[0];
        worst_gain = std::max(worst_gain, texels[1] / std::max(texels[0], 1e-9));
    }
    check(every_view_gains,
          "a nearer first split gives a point 4 m ahead smaller texels in every direction (worst ratio " +
              std::to_string(worst_gain) + ")");
}

/// The first cascade that holds light-space point @p point in its usable part; the count for none.
auto find_holding_cascade(const cascade_placement& placement, const placement_vec3& point) -> std::uint32_t
{
    for(std::uint32_t cascade = 0; cascade < placement.count; ++cascade)
    {
        if(is_in_usable_crop(placement.crops[cascade], point))
        {
            return cascade;
        }
    }
    return placement.count;
}

void test_first_cascade_holds_the_nearest_view()
{
    std::printf("test_first_cascade_holds_the_nearest_view\n");
    // Every point of the view up to where the first cascade's section ends reads the first cascade, for every camera
    // and sun direction and every split set: the nearest surfaces the camera sees get the sharpest shadows, whatever
    // the scene holds.
    std::size_t points = 0;
    std::size_t elsewhere = 0;
    std::size_t short_sections = 0;
    for(const auto& splits : placement_split_sets)
    {
        for(const auto& view : make_view_sweep())
        {
            const auto input = make_input(view, splits);
            const auto placement = place_cascades(input);
            const auto& first = placement.crops[0];
            short_sections += first.section_far < first.guaranteed_reach * (1.0f - 1e-5f) ? 1u : 0u;
            for(const auto& point : make_view_points(input))
            {
                if(point.z > double(first.section_far))
                {
                    continue;
                }
                ++points;
                elsewhere += find_holding_cascade(placement, to_light_space(input.camera_to_light, point)) == 0 ? 0u : 1u;
            }
        }
    }
    check(points > 0 && elsewhere == 0,
          "every point of the view before the first cascade's section ends reads the first cascade (" +
              std::to_string(elsewhere) + " of " + std::to_string(points) + " read another)");
    check(short_sections == 0, "the first cascade's section reaches its guaranteed depth in every view");
}

/// The farthest a crop's centre moves across the map in one step of @p steps, each placing the cascades for
/// @p step_view(view, step), in metres of light space.
template<typename StepView>
auto get_largest_cascade_step(const placement_view& view, int steps, const StepView& step_view) -> double
{
    double largest = 0.0;
    double previous[max_cascade_count][2] = {};
    for(int step = 0; step <= steps; ++step)
    {
        auto input = make_input(step_view(view, step));
        input.stabilize = false;
        const auto placement = place_cascades(input);
        for(std::uint32_t cascade = 0; cascade < placement.count; ++cascade)
        {
            const auto& crop = placement.crops[cascade];
            const double center[2] = {-double(crop.offset[0]) / double(crop.scale), -double(crop.offset[1]) / double(crop.scale)};
            if(step > 0)
            {
                largest = std::max(largest, std::hypot(center[0] - previous[cascade][0], center[1] - previous[cascade][1]));
            }
            previous[cascade][0] = center[0];
            previous[cascade][1] = center[1];
        }
    }
    return largest;
}

void test_small_moves_move_cascades_a_little()
{
    std::printf("test_small_moves_move_cascades_a_little\n");
    // A camera near the ground looking ahead, one raised looking down at the ground, and one high over it.
    placement_view low;
    low.position = {5.0, 4.5, -3.0};
    low.pitch = -8.0;
    low.yaw = 20.0;
    placement_view raised = low;
    raised.position = {0.0, 26.0, 0.0};
    raised.pitch = -48.0;
    raised.yaw = 30.0;
    placement_view high = low;
    high.position = {-7.0, 60.0, 4.0};
    high.pitch = -25.0;
    high.yaw = 200.0;
    const double move_step = 0.02;
    const double turn_step = 0.02;
    double worst_move = 0.0;
    double worst_turn = 0.0;
    for(placement_view view : {low, raised, high})
    {
        view.sun_azimuth = 60.0;
        view.sun_elevation = 35.0;
        worst_move = std::max(worst_move,
                              get_largest_cascade_step(view,
                                                       200,
                                                       [&](placement_view moved, int step)
                                                       {
                                                           const placement_vec3 forward = direction_from(moved.yaw, 0.0);
                                                           moved.position.x += forward.x * move_step * double(step);
                                                           moved.position.z += forward.z * move_step * double(step);
                                                           return moved;
                                                       }));
        worst_turn = std::max(worst_turn,
                              get_largest_cascade_step(view,
                                                       200,
                                                       [&](placement_view turned, int step)
                                                       {
                                                           turned.yaw += turn_step * double(step);
                                                           return turned;
                                                       }));
    }
    std::printf("  the farthest a crop moved in one step: %.3f m moving, %.3f m turning\n", worst_move, worst_turn);
    check(worst_move < 0.25,
          "moving the camera 2 cm moves no crop by more than 25 cm (worst " + std::to_string(worst_move) + " m)");
    check(worst_turn < 0.25,
          "turning the camera 0.02 degrees moves no crop by more than 25 cm (worst " + std::to_string(worst_turn) + " m)");
}

void test_fade_start_and_practical_splits()
{
    std::printf("test_fade_start_and_practical_splits\n");
    check_near(get_cascade_fade_start(200.0f, 20.0f), 0.9f, 1e-6f, "a 20 m border fades the last 10 percent of 200 m");
    check(get_cascade_fade_start(200.0f, 0.0f) < 1.0f, "a border of 0 still leaves the fade a width");
    check_near(get_cascade_fade_start(200.0f, 500.0f), 0.0f, 1e-6f, "a border past the Shadow Distance fades from the camera");
    check(get_cascade_fade_start(0.0f, 20.0f) < 1.0f && get_cascade_fade_start(0.0f, 20.0f) > 0.9f,
          "no Shadow Distance gives the narrowest fade");
    check(get_cascade_fade_start(200.0f, std::nanf("")) > 0.9f, "a border that is not a number gives the narrowest fade");

    const float near_plane = 0.2f;
    const float far_plane = 200.0f;
    for(std::uint32_t index = 0; index < max_cascade_count; ++index)
    {
        const double share = double(index + 1) / double(max_cascade_count);
        const double log_split = double(near_plane) * std::pow(double(far_plane / near_plane), share);
        const double uniform_split = double(near_plane) + double(far_plane - near_plane) * share;
        check_near(get_practical_split_depth(near_plane, far_plane, 1.0f, index, max_cascade_count),
                   float(log_split),
                   1e-3f,
                   "a distribution of 1 splits logarithmically");
        check_near(get_practical_split_depth(near_plane, far_plane, 0.0f, index, max_cascade_count),
                   float(uniform_split),
                   1e-3f,
                   "a distribution of 0 splits uniformly");
    }
    check_near(get_practical_split_depth(near_plane, far_plane, 0.6f, max_cascade_count - 1, max_cascade_count),
               far_plane,
               1e-3f,
               "the last split ends at the Shadow Distance");
    check_near(get_practical_split_depth(near_plane, far_plane, std::nanf(""), 0, max_cascade_count),
               get_practical_split_depth(near_plane, far_plane, 1.0f, 0, max_cascade_count),
               1e-5f,
               "a distribution that is not a number splits logarithmically");
}

void run_cascade_placement_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_sizes_hold_for_every_view());
    RUN_CASE(test_crops_sit_on_absolute_grids());
    RUN_CASE(test_nesting_lies_in_the_crop());
    RUN_CASE(test_dither_keeps_to_the_world());
    RUN_CASE(test_every_view_point_is_covered());
    RUN_CASE(test_cascades_keep_slice_spheres());
    RUN_CASE(test_splits_end_the_slices());
    RUN_CASE(test_nearer_split_sharpens_near_ground());
    RUN_CASE(test_first_cascade_holds_the_nearest_view());
    RUN_CASE(test_small_moves_move_cascades_a_little());
    RUN_CASE(test_fade_start_and_practical_splits());
}

} // namespace

REGISTER_TEST_SUITE("cascade placement", run_cascade_placement_suite)
