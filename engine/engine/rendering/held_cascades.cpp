#include "held_cascades.h"

#include <engine/rendering/camera.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace unravel
{
namespace shadow
{
namespace
{

/// How far ahead of the camera a cascade is placed at most, as a share of its slack: the rest is for a camera that turns back.
constexpr double cascade_lead_share = 0.65;
/// The share of its slack below which a cascade is placed anew early. Less than one placed ahead has left, which would be placed
/// anew over and over.
constexpr double cascade_early_share = 0.15;
static_assert(cascade_early_share < 1.0 - cascade_lead_share);
/// How many times its slack a camera may have moved a cascade for it to be placed ahead: past that it jumped.
constexpr double cascade_most_travel = 6.0;
/// How far in from the sides of what receivers read of a stabilized cascade the part ends that the next one leaves to it, as a share
/// of its map's edge: it is placed anew a few times before that part no longer lies in it.
constexpr float cascade_left_out_margin = 1.0f / 16.0f;
/// How far the sides of a held view stand off, as a share of the Shadow Distance.
constexpr float cascade_view_margin = 0.02f;

/// Whether @p a and @p b differ at most in where the camera is and faces.
auto is_same_but_camera(const cascade_placement_input& a, cascade_placement_input b) -> bool
{
    std::copy(std::begin(a.camera_to_light), std::end(a.camera_to_light), std::begin(b.camera_to_light));
    return a == b;
}

auto is_same_place(const cascade_crop& a, const cascade_crop& b) -> bool
{
    return a.offset[0] == b.offset[0] && a.offset[1] == b.offset[1] && a.depth_center == b.depth_center;
}

/// How far a crop may lie off the section of @p placed on @p axis, in metres of light space, above 0.
auto get_slack(const cascade_crop& placed, const cascade_placement_input& input, int axis) -> double
{
    const double readable = double(placed.half_size) * get_cascade_receiver_share(input.map_size);
    return std::max(readable - double(placed.section_half[axis]), 1.0e-6);
}

/// The share left of what @p held may lie off the section of @p placed, 1 where it is centred on it: negative where it no longer
/// serves.
auto get_slack_left(const cascade_crop& held, const cascade_crop& placed, const cascade_placement_input& input) -> double
{
    if(!input.stabilize)
    {
        return is_same_place(held, placed) ? 1.0 : -1.0;
    }
    const double depth_slack = double(input.far_plane) * double(cascade_depth_slack_share);
    double used = std::abs(double(held.depth_center) - double(placed.depth_center)) / depth_slack;
    for(int axis = 0; axis < 2; ++axis)
    {
        const double center = -double(held.offset[axis]) / double(held.scale);
        const double shift = std::abs(center - double(placed.section_center[axis]));
        used = std::max(used, shift / get_slack(placed, input, axis));
    }
    return 1.0 - used;
}

/// Moves @p placed ahead of the section it is over, the way that moved since @p held was placed.
void lead_camera(cascade_crop& placed, const cascade_crop& held, const cascade_placement_input& input)
{
    double moved[2] = {};
    double travel = 0.0;
    // What snapping the crop to whole texels may take of its slack.
    double snap_share = 0.0;
    for(int axis = 0; axis < 2; ++axis)
    {
        const double slack = get_slack(placed, input, axis);
        moved[axis] = double(placed.section_center[axis]) - double(held.section_center[axis]);
        travel = std::max(travel, std::abs(moved[axis]) / slack);
        snap_share = std::max(snap_share, 0.5 * double(cascade_snap_texels) * double(placed.texel_world) / slack);
    }
    if(!input.stabilize || travel <= 0.0 || travel > cascade_most_travel || snap_share >= cascade_lead_share)
    {
        return;
    }
    const double lead = (cascade_lead_share - snap_share) / travel;
    center_cascade_crop(placed,
                        input,
                        double(placed.section_center[0]) + moved[0] * lead,
                        double(placed.section_center[1]) + moved[1] * lead);
}

/// The part of @p crop that receivers read, a box of light space from the origin.
auto get_receiver_box(const cascade_crop& crop, float far_plane) -> math::bbox
{
    const float half = crop.half_size * (1.0f - 2.0f * cascade_edge_band);
    const math::vec3 center(-crop.offset[0] / crop.scale, -crop.offset[1] / crop.scale, crop.depth_center);
    const math::vec3 extents(half, half, far_plane);
    return {center - extents, center + extents};
}

/// What the cascade after @p nearer leaves to it: less than receivers read of a stabilized one, which moves.
auto get_left_out(const cascade_crop& nearer, const cascade_placement_input& input) -> math::bbox
{
    math::bbox box = get_receiver_box(nearer, input.far_plane);
    if(input.stabilize)
    {
        const float side = 2.0f * nearer.half_size * cascade_left_out_margin;
        const math::vec3 margin(side, side, 2.0f * input.far_plane * cascade_depth_slack_share);
        box.min += margin;
        box.max -= margin;
    }
    return box;
}

auto lies_in(const math::bbox& inner, const math::bbox& outer) -> bool
{
    return outer.contains_point(inner.min) && outer.contains_point(inner.max);
}

} // namespace

void held_cascades::update(const cascade_placement_input& input,
                           const math::vec3& light_direction,
                           const camera& cam,
                           bool keeps_maps)
{
    const bool is_turning = count_ != 0 && light_direction != light_direction_;
    if(is_turning || !is_same_but_camera(input, input_))
    {
        count_ = 0;
    }
    input_ = input;
    light_direction_ = light_direction;
    // Every cascade of a light that turns is drawn again, so a wider view would only add casters.
    const bool holds_view = keeps_maps && !is_turning;

    const cascade_placement placed = place_cascades(input);
    const std::uint32_t due = find_due(placed, cam, holds_view);
    for(std::uint32_t index = 0; index < placed.count; ++index)
    {
        auto& cascade = cascades_[index];
        // The one before it may just have moved.
        const bool is_left_out_due =
            index > 0 && !lies_in(cascade.left_out, get_receiver_box(cascades_[index - 1].crop, input.far_plane));
        if((due & (1u << index)) != 0u || is_left_out_due)
        {
            renew(index, placed.crops[index], cam, holds_view);
        }
        else if(!holds_view && cascade.seen.find() != nullptr)
        {
            cascade.seen.reset();
            cascade.serial = ++serial_;
        }
    }
    count_ = placed.count;
}

auto held_cascades::find_due(const cascade_placement& placed, const camera& cam, bool holds_view) const -> std::uint32_t
{
    if(count_ == 0)
    {
        return (1u << placed.count) - 1u;
    }
    std::uint32_t due = 0;
    std::uint32_t early = 0;
    double least_left = cascade_early_share;
    for(std::uint32_t index = 0; index < placed.count; ++index)
    {
        const auto& cascade = cascades_[index];
        const double left = get_slack_left(cascade.crop, placed.crops[index], input_);
        const bool is_due = left < 0.0 || (holds_view && !cascade.seen.serves(cam));
        due |= is_due ? 1u << index : 0u;
        if(left < least_left)
        {
            early = 1u << index;
            least_left = left;
        }
    }
    return due != 0u ? due : early;
}

void held_cascades::renew(std::uint32_t index, const cascade_crop& placed, const camera& cam, bool holds_view)
{
    auto& cascade = cascades_[index];
    const cascade_crop last = std::exchange(cascade.crop, placed);
    if(count_ != 0)
    {
        lead_camera(cascade.crop, last, input_);
    }
    cascade.left_out = index > 0 ? get_left_out(cascades_[index - 1].crop, input_) : math::bbox{};
    cascade.seen.reset();
    if(holds_view)
    {
        cascade.seen.hold(cam, input_.far_plane * cascade_view_margin);
    }
    cascade.serial = ++serial_;
}

} // namespace shadow
} // namespace unravel
