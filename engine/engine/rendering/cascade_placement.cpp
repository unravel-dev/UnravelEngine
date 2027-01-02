#include "cascade_placement.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{
namespace shadow
{
namespace
{

/// Bisection steps for a reach: far below a micrometre at any Shadow Distance.
constexpr int CASCADE_REACH_STEPS = 48;
/// A crop's half width rounds up to a sixteenth of a metre, and while stabilized to a 64th of a metre of scale.
constexpr double CASCADE_HALF_SIZE_ROUNDING = 16.0;
constexpr double CASCADE_SCALE_QUANTIZER = 64.0;
/// Largest share of the Shadow Distance the last cascade's fade starts at: the fade keeps a width.
constexpr float CASCADE_FADE_START_MAX = 0.999f;
/// Smallest map edge the placement reasons about, in texels.
constexpr std::uint32_t CASCADE_MIN_MAP_SIZE = 16;
/// Smallest Near Plane, in metres: the logarithmic split divides by it.
constexpr double CASCADE_MIN_NEAR_PLANE = 0.001;

/// The camera's lens: the half extents of the view at unit depth.
struct cascade_lens
{
    double half_width = 0.0;
    double half_height = 0.0;
};

/// The view depths that the cascades cover.
struct cascade_depths
{
    double near_depth = 0.0;
    double far_depth = 0.0;
};

auto get_cascade_lens(const cascade_settings& settings) -> cascade_lens
{
    const double half_height = std::tan(double(settings.fov_y_degrees) * 3.14159265358979323846 / 360.0);
    return {half_height * double(settings.aspect), half_height};
}

auto get_cascade_depths(const cascade_settings& settings) -> cascade_depths
{
    const double near_depth = std::max(double(settings.near_plane), CASCADE_MIN_NEAR_PLANE);
    return {near_depth, std::max(double(settings.far_plane), near_depth * 2.0)};
}

/// Light-space bounds of a section of the view.
struct cascade_section_bounds
{
    double min[3] = {std::numeric_limits<double>::max(),
                     std::numeric_limits<double>::max(),
                     std::numeric_limits<double>::max()};
    double max[3] = {std::numeric_limits<double>::lowest(),
                     std::numeric_limits<double>::lowest(),
                     std::numeric_limits<double>::lowest()};

    /// Half of the larger of the section's widths across the map.
    auto get_half_extent() const -> double
    {
        return 0.5 * std::max(max[0] - min[0], max[1] - min[1]);
    }

    auto get_center(int axis) const -> double
    {
        return 0.5 * (min[axis] + max[axis]);
    }
};

/// The slack of a stabilized crop to each side of its map, in texels: more than snapping it to whole texels takes of it.
auto get_cascade_slack_texels(std::uint32_t map_size, bool is_last) -> double
{
    const double share = double(is_last ? last_cascade_slack_share : cascade_slack_share);
    return std::max(double(map_size) * share, double(cascade_snap_texels));
}

/// Share of a crop's half width that the section it is placed over may take on the maps of @p input: what receivers can read less
/// the crop's slack. @p is_last: of the last cascade.
auto get_cascade_usable_share(const cascade_placement_input& input, bool is_last) -> double
{
    const std::uint32_t map_size = std::max(input.map_size, CASCADE_MIN_MAP_SIZE);
    const double slack = input.stabilize ? get_cascade_slack_texels(map_size, is_last) : 0.0;
    // A texel is 2 / map_size of the half width.
    return get_cascade_receiver_share(map_size) - 2.0 * slack / double(map_size);
}

/// Radius of the sphere around the corners' average of the view section [near_depth, far_depth]: its far corners are
/// the farthest from that centre. The same for every way the camera faces.
auto get_cascade_section_radius(const cascade_lens& lens, double near_depth, double far_depth) -> double
{
    const double spread = lens.half_width * lens.half_width + lens.half_height * lens.half_height;
    const double half_depth = 0.5 * (far_depth - near_depth);
    return std::sqrt(spread * far_depth * far_depth + half_depth * half_depth);
}

/// Light-space bounds of the eight corners of the view section [near_depth, far_depth]: the section is convex, so its
/// corners bound it.
auto get_cascade_section_bounds(const cascade_lens& lens,
                                const float* camera_to_light,
                                double near_depth,
                                double far_depth) -> cascade_section_bounds
{
    cascade_section_bounds bounds;
    for(const double depth : {near_depth, far_depth})
    {
        for(const double side_x : {-1.0, 1.0})
        {
            for(const double side_y : {-1.0, 1.0})
            {
                const double x = side_x * lens.half_width * depth;
                const double y = side_y * lens.half_height * depth;
                for(int axis = 0; axis < 3; ++axis)
                {
                    const double value = x * double(camera_to_light[axis]) + y * double(camera_to_light[4 + axis]) +
                                         depth * double(camera_to_light[8 + axis]) + double(camera_to_light[12 + axis]);
                    bounds.min[axis] = std::min(bounds.min[axis], value);
                    bounds.max[axis] = std::max(bounds.max[axis], value);
                }
            }
        }
    }
    return bounds;
}

/// View depth where cascade @p index of @p count ends its slice: its split (Split 1 to 3), kept in order between
/// @p slice_near, where the slice starts, and far_depth; the last slice ends at far_depth. A split that is not a
/// number ends the slice where it starts.
auto get_cascade_slice_end(const cascade_placement_input& input,
                           double slice_near,
                           double far_depth,
                           std::uint32_t index,
                           std::uint32_t count) -> double
{
    if(index + 1 >= count)
    {
        return far_depth;
    }
    const double split = double(input.split_ends[index]);
    return std::isfinite(split) ? std::clamp(split, slice_near, far_depth) : slice_near;
}

/// Half width of a crop that holds a sphere of @p radius: rounded up to steady values, so it changes only with the
/// settings and the lens.
auto get_cascade_rounded_half_size(double radius, bool stabilize) -> double
{
    double half_size = std::ceil(radius * CASCADE_HALF_SIZE_ROUNDING) / CASCADE_HALF_SIZE_ROUNDING;
    if(stabilize)
    {
        half_size = std::ceil(half_size * CASCADE_SCALE_QUANTIZER) / CASCADE_SCALE_QUANTIZER;
    }
    return std::max(half_size, 1.0 / CASCADE_HALF_SIZE_ROUNDING);
}

/// The farthest depth in [start, far_depth] at which @p fits still holds, given that it holds up to some depth and
/// not past it; @p start when it never holds past it. @p steps halvings narrow it down.
template<typename Fits>
auto find_cascade_farthest_fit(double start, double far_depth, const Fits& fits, int steps = CASCADE_REACH_STEPS) -> double
{
    if(start >= far_depth || fits(far_depth))
    {
        return far_depth;
    }
    double fitting = start;
    double failing = far_depth;
    for(int step = 0; step < steps; ++step)
    {
        const double middle = 0.5 * (fitting + failing);
        if(fits(middle))
        {
            fitting = middle;
        }
        else
        {
            failing = middle;
        }
    }
    return fitting;
}

/// Crop offset @p offset moved to the nearest step of cascade_snap_texels whole texels of absolute light space (the origin's own
/// light-space position @p origin taken out, then put back): the grid stays fixed to the world wherever the origin is.
auto snap_cascade_offset(double offset, double scale, double origin, std::uint32_t map_size) -> double
{
    const double steps = double(map_size) * 0.5 / double(cascade_snap_texels);
    const double origin_offset = scale * origin;
    return std::round((offset - origin_offset) * steps) / steps + origin_offset;
}

/// Sets each crop's fixed size, the end of its slice and the depth it holds whichever way the camera faces.
void size_cascades(cascade_placement& placement,
                   const cascade_placement_input& input,
                   const cascade_lens& lens,
                   double near_depth,
                   double far_depth,
                   double usable_share)
{
    const std::uint32_t map_size = std::max(input.map_size, CASCADE_MIN_MAP_SIZE);
    double slice_near = near_depth;
    double reach = near_depth;
    for(std::uint32_t index = 0; index < placement.count; ++index)
    {
        auto& crop = placement.crops[index];
        const double slice_far = get_cascade_slice_end(input, slice_near, far_depth, index, placement.count);
        double half_size = 0.0;
        if(index + 1 < placement.count)
        {
            half_size = get_cascade_rounded_half_size(get_cascade_section_radius(lens, slice_near, slice_far),
                                                      input.stabilize);
            // The usable part from the size the crop stores, as the placement reads it.
            const double usable = double(float(half_size)) * usable_share;
            const double start = reach;
            reach = find_cascade_farthest_fit(start,
                                              far_depth,
                                              [&](double depth)
                                              {
                                                  return get_cascade_section_radius(lens, start, depth) <= usable;
                                              });
        }
        else
        {
            // The whole view in any direction: the sphere of [near, far] inside the usable part. The cascades before it
            // reach farther or less far as the camera turns, and the last one holds whatever they leave.
            half_size = get_cascade_rounded_half_size(get_cascade_section_radius(lens, near_depth, far_depth) /
                                                          get_cascade_usable_share(input, true),
                                                      input.stabilize);
            reach = far_depth;
        }
        crop.half_size = float(half_size);
        const double scale = 1.0 / double(crop.half_size);
        crop.scale = float(scale);
        crop.texel_world = float(2.0 * half_size / double(map_size));
        crop.split_far = float(slice_far);
        crop.guaranteed_reach = float(reach);
        slice_near = slice_far;
    }
}

/// Notes in @p crop the section of the view [@p section_near, @p section_far] it is placed over, which @p bounds holds, and
/// centres it there and its depth range on @p depth_center.
void place_cascade_over_section(cascade_crop& crop,
                                const cascade_placement_input& input,
                                const cascade_section_bounds& bounds,
                                double depth_center,
                                double section_near,
                                double section_far)
{
    crop.section_near = float(section_near);
    crop.section_far = float(section_far);
    crop.section_center[0] = float(bounds.get_center(0));
    crop.section_center[1] = float(bounds.get_center(1));
    crop.section_half[0] = float(bounds.max[0] - bounds.get_center(0));
    crop.section_half[1] = float(bounds.max[1] - bounds.get_center(1));
    crop.depth_center = float(depth_center);
    center_cascade_crop(crop, input, bounds.get_center(0), bounds.get_center(1));
}

/// Places @p crop over the section of the view from @p covered to the farthest depth whose section fits its usable
/// part; returns that depth.
auto place_cascade_over_view(cascade_crop& crop,
                             const cascade_placement_input& input,
                             const cascade_lens& lens,
                             double covered,
                             double far_depth,
                             double usable_share) -> double
{
    const double usable = double(crop.half_size) * usable_share;
    const double section_near = std::min(covered, far_depth);
    const double section_far = find_cascade_farthest_fit(section_near,
                                                         far_depth,
                                                         [&](double depth)
                                                         {
                                                             return get_cascade_section_bounds(lens,
                                                                                               input.camera_to_light,
                                                                                               section_near,
                                                                                               depth)
                                                                        .get_half_extent() <= usable;
                                                         });
    const auto bounds = get_cascade_section_bounds(lens, input.camera_to_light, section_near, section_far);
    place_cascade_over_section(crop, input, bounds, bounds.get_center(2), section_near, section_far);
    return section_far;
}

/// Places the last crop over the whole view, its depth range centred on the view before the fade: the receivers past
/// it fade out, and the range (+-Shadow Distance) cannot always hold the whole view.
void place_last_cascade(cascade_crop& crop,
                        const cascade_placement_input& input,
                        const cascade_lens& lens,
                        double near_depth,
                        double far_depth)
{
    const auto bounds = get_cascade_section_bounds(lens, input.camera_to_light, near_depth, far_depth);
    const double fade_start = std::isfinite(input.fade_start)
                                  ? std::clamp(double(input.fade_start), 0.0, double(CASCADE_FADE_START_MAX))
                                  : double(CASCADE_FADE_START_MAX);
    const double unfaded_far = std::max(near_depth, far_depth * fade_start);
    const double depth_center = get_cascade_section_bounds(lens, input.camera_to_light, near_depth, unfaded_far).get_center(2);
    place_cascade_over_section(crop, input, bounds, depth_center, near_depth, far_depth);
}

/// Places the crops before the last over the view section after section from the Near Plane, the last crop over the
/// whole view.
void place_cascade_sections(cascade_placement& placement,
                            const cascade_placement_input& input,
                            const cascade_lens& lens,
                            double near_depth,
                            double far_depth,
                            double usable_share)
{
    double covered = near_depth;
    for(std::uint32_t index = 0; index + 1 < placement.count; ++index)
    {
        covered = place_cascade_over_view(placement.crops[index], input, lens, covered, far_depth, usable_share);
    }
    place_last_cascade(placement.crops[placement.count - 1], input, lens, near_depth, far_depth);
}

} // namespace

auto get_cascade_receiver_share(std::uint32_t map_size) -> double
{
    return 1.0 - 2.0 * double(cascade_edge_band) - 3.0 / double(std::max(map_size, CASCADE_MIN_MAP_SIZE));
}

void center_cascade_crop(cascade_crop& crop, const cascade_placement_input& input, double center_x, double center_y)
{
    const std::uint32_t map_size = std::max(input.map_size, CASCADE_MIN_MAP_SIZE);
    const double scale = double(crop.scale);
    const double centers[2] = {center_x, center_y};
    for(int axis = 0; axis < 2; ++axis)
    {
        const double offset = -scale * centers[axis];
        crop.offset[axis] = float(input.stabilize ? snap_cascade_offset(offset, scale, input.origin_light[axis], map_size) : offset);
    }
}

auto get_practical_split_depth(float near_depth,
                               float far_depth,
                               float distribution,
                               std::uint32_t index,
                               std::uint32_t count) -> float
{
    const double near_clamped = std::max(double(near_depth), CASCADE_MIN_NEAR_PLANE);
    const double far_clamped = std::max(double(far_depth), near_clamped * 2.0);
    const double blend = std::isfinite(distribution) ? std::clamp(double(distribution), 0.0, 1.0) : 1.0;
    const double share = double(index + 1) / double(std::max(count, std::uint32_t(1)));
    const double log_split = near_clamped * std::pow(far_clamped / near_clamped, share);
    const double uniform_split = near_clamped + (far_clamped - near_clamped) * share;
    return float(blend * (log_split - uniform_split) + uniform_split);
}

auto get_cascade_fade_start(float far_depth, float border) -> float
{
    if(!(far_depth > 0.0f) || !std::isfinite(border))
    {
        return CASCADE_FADE_START_MAX;
    }
    return std::clamp((far_depth - border) / far_depth, 0.0f, CASCADE_FADE_START_MAX);
}

auto place_cascades(const cascade_placement_input& input) -> cascade_placement
{
    cascade_placement placement;
    placement.count = std::clamp(input.cascade_count, std::uint32_t(1), max_cascade_count);

    const auto [near_depth, far_depth] = get_cascade_depths(input);
    const cascade_lens lens = get_cascade_lens(input);
    // Of the cascades before the last.
    const double usable_share = get_cascade_usable_share(input, false);

    size_cascades(placement, input, lens, near_depth, far_depth, usable_share);
    place_cascade_sections(placement, input, lens, near_depth, far_depth, usable_share);
    return placement;
}

void place_cascade_again(cascade_crop& crop, const cascade_placement_input& input, bool is_last)
{
    const cascade_lens lens = get_cascade_lens(input);
    if(is_last)
    {
        const auto [near_depth, far_depth] = get_cascade_depths(input);
        place_last_cascade(crop, input, lens, near_depth, far_depth);
        return;
    }
    const double section_near = double(crop.section_near);
    const double section_far = double(crop.section_far);
    const auto bounds = get_cascade_section_bounds(lens, input.camera_to_light, section_near, section_far);
    place_cascade_over_section(crop, input, bounds, bounds.get_center(2), section_near, section_far);
}

auto get_cascade_dither_origin(const cascade_crop& crop, const double origin_light[3], std::uint32_t map_size)
    -> cascade_dither_origin
{
    const double half_map = double(map_size) * 0.5;
    const double scale = double(crop.scale);
    // The crop's offset in texels of the absolute grid: whole for a stabilized crop (snap_cascade_offset).
    const double grid_x = std::round((double(crop.offset[0]) - scale * origin_light[0]) * half_map);
    const double grid_y = std::round((double(crop.offset[1]) - scale * origin_light[1]) * half_map);
    const double period = double(cascade_dither_period);
    const auto wrap = [period](double pixel)
    {
        return float(pixel - std::floor(pixel / period) * period);
    };
    // Grid texel w lies in map column w + grid_x + half_map and, the rows running down the map, in map row
    // half_map - grid_y - 1 - w: counted from these, a pixel names its texel of the world (mirrored in y).
    return {wrap(grid_x + half_map), wrap(half_map - grid_y - 1.0)};
}

} // namespace shadow
} // namespace unravel
