#include "held_cascades.h"

#include <engine/rendering/camera.h>

#include <bx/math.h>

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
/// How far in from the sides of what receivers read of a cascade the part ends that the next one leaves to it, as a share
/// of its map's edge: it is placed anew a few times before that part no longer lies in it.
constexpr float cascade_left_out_margin = 1.0f / 16.0f;
/// How far the sides of a held view stand off, as a share of the Shadow Distance.
constexpr float cascade_view_margin = 0.02f;

/// How far the edge of a shadow may step when a cascade is drawn again for a light that turned, in texels of its map: less than the
/// filter blurs it by.
constexpr double cascade_turn_texels = 0.5;
/// That step is for a caster as far from what it shadows as this share of the Shadow Distance.
constexpr double cascade_turn_reach_share = 0.25;
/// For how many turns of a light a cascade has to last to be drawn for a view wider than the camera's, which takes more casters.
constexpr double cascade_least_turns = 2.0;
/// A light may turn less often than views are drawn, so it counts as turning for twice the updates between its last two turns: for so
/// many at least and at most.
constexpr std::uint32_t cascade_least_settle_updates = 12;
constexpr std::uint32_t cascade_settle_updates = 128;

/// The light space of a light that shines along @p light_direction, from @p origin.
auto make_light_space(const math::vec3& light_direction, const math::vec3& origin) -> cascade_light_space
{
    cascade_light_space light;
    light.direction = light_direction;
    // +Y is up, or +Z for a light that shines nearly straight down or up.
    const bx::Vec3 direction = bx::normalize(bx::Vec3{light_direction.x, light_direction.y, light_direction.z});
    bx::Vec3 up = {0.0f, 1.0f, 0.0f};
    if(bx::abs(bx::dot(direction, up)) > 0.99f)
    {
        up = {0.0f, 0.0f, 1.0f};
    }
    bx::mtxLookAt(math::value_ptr(light.view), bx::Vec3{0.0f, 0.0f, 0.0f}, direction, up);
    const math::dvec3 origin_light = math::dmat3(light.view) * math::dvec3(origin);
    std::copy_n(math::value_ptr(origin_light), 3, light.origin);
    return light;
}

/// The radians a light may turn while the cascade @p crop is kept.
auto get_allowed_turn(const cascade_crop& crop, const cascade_settings& settings) -> double
{
    return cascade_turn_texels * double(crop.texel_world) / (cascade_turn_reach_share * double(settings.far_plane));
}

/// The share left of the @p allowed radians between @p held and @p now: negative where the light turned further.
auto get_turn_left(const cascade_light_space& held, const cascade_light_space& now, double allowed) -> double
{
    if(held.direction == now.direction)
    {
        return 1.0;
    }
    const double turn = double(math::length(now.direction - held.direction));
    return turn > allowed ? -1.0 : 1.0 - turn / allowed;
}

/// The box around @p box, of the space @p from, in the space @p to.
auto turn_box(const math::bbox& box, const cascade_light_space& from, const cascade_light_space& to) -> math::bbox
{
    if(from.direction == to.direction)
    {
        return box;
    }
    return math::bbox::mul(box, to.view * math::transpose(from.view));
}

auto is_same_place(const cascade_crop& a, const cascade_crop& b) -> bool
{
    return a.offset[0] == b.offset[0] && a.offset[1] == b.offset[1] && a.depth_center == b.depth_center;
}

/// How far a crop may lie off the section of @p placed on @p axis, in metres of light space, above 0.
auto get_slack(const cascade_crop& placed, const cascade_settings& settings, int axis) -> double
{
    const double readable = double(placed.half_size) * get_cascade_receiver_share(settings.map_size);
    return std::max(readable - double(placed.section_half[axis]), 1.0e-6);
}

/// The share left of what @p held may lie off the section of @p placed, 1 where it is centred on it: negative where it no longer
/// serves.
auto get_slack_left(const cascade_crop& held, const cascade_crop& placed, const cascade_settings& settings) -> double
{
    if(!settings.stabilize)
    {
        return is_same_place(held, placed) ? 1.0 : -1.0;
    }
    const double depth_slack = double(settings.far_plane) * double(cascade_depth_slack_share);
    double used = std::abs(double(held.depth_center) - double(placed.depth_center)) / depth_slack;
    for(int axis = 0; axis < 2; ++axis)
    {
        const double center = -double(held.offset[axis]) / double(held.scale);
        const double shift = std::abs(center - double(placed.section_center[axis]));
        used = std::max(used, shift / get_slack(placed, settings, axis));
    }
    return 1.0 - used;
}

/// Moves @p placed ahead of the section it is over, the way that moved since @p held was placed, which would be placed as @p moved_to
/// now in its own light space.
void lead_camera(cascade_crop& placed, const cascade_crop& held, const cascade_crop& moved_to, const cascade_placement_input& input)
{
    double moved[2] = {};
    double travel = 0.0;
    // What snapping the crop to whole texels may take of its slack.
    double snap_share = 0.0;
    for(int axis = 0; axis < 2; ++axis)
    {
        const double slack = get_slack(placed, input, axis);
        moved[axis] = double(moved_to.section_center[axis]) - double(held.section_center[axis]);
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

/// What the cascade after @p nearer leaves to it: less than receivers read of it, which moves with the camera and the light.
auto get_left_out(const cascade_crop& nearer, const cascade_settings& settings) -> math::bbox
{
    const math::bbox box = get_receiver_box(nearer, settings.far_plane);
    const float side = 2.0f * nearer.half_size * cascade_left_out_margin;
    const math::vec3 margin(side, side, 2.0f * settings.far_plane * cascade_depth_slack_share);
    return {box.min + margin, box.max - margin};
}

auto lies_in(const math::bbox& inner, const math::bbox& outer) -> bool
{
    return outer.contains_point(inner.min) && outer.contains_point(inner.max);
}

} // namespace

void held_cascades::update(const cascade_settings& settings,
                           const math::vec3& origin,
                           const math::vec3& light_direction,
                           const camera& cam,
                           bool keeps_maps)
{
    if(settings != settings_ || origin != origin_)
    {
        count_ = 0;
    }
    settings_ = settings;
    origin_ = origin;
    note_turn(light_direction);

    placed_cascades now;
    now.light = make_light_space(light_direction, origin);
    now.input = make_input(now.light, cam);
    now.placement = place_cascades(now.input);
    const held_fits fits = get_fits(now, cam, keeps_maps);
    const std::uint32_t due = find_due(fits, now.placement.count);
    const math::mat4 view_proj = cam.get_view_projection_unjittered().get_matrix();
    const bool is_camera_moved = std::exchange(camera_view_proj_, view_proj) != view_proj;
    for(std::uint32_t index = 0; index < now.placement.count; ++index)
    {
        auto& cascade = cascades_[index];
        // The one before it may just have moved.
        if((due & (1u << index)) != 0u || is_left_out_due(index))
        {
            renew(index, now, fits[index], cam);
        }
        else if(!keeps_maps && cascade.seen.find() != nullptr)
        {
            cascade.seen.reset();
            cascade.serial = ++serial_;
        }
        else if(is_camera_moved && cascade.seen.find() == nullptr)
        {
            cascade.serial = ++serial_;
        }
    }
    count_ = now.placement.count;
}

void held_cascades::note_turn(const math::vec3& light_direction)
{
    const double turn = double(math::length(light_direction - std::exchange(light_direction_, light_direction)));
    still_updates_ = std::min(still_updates_ + 1, cascade_settle_updates);
    if(count_ == 0)
    {
        turn_ = 0.0;
    }
    else if(turn > 0.0)
    {
        turn_gap_ = still_updates_;
        turn_ = turn / double(turn_gap_);
        still_updates_ = 0;
    }
    else if(still_updates_ >= std::clamp(2 * turn_gap_, cascade_least_settle_updates, cascade_settle_updates))
    {
        turn_ = 0.0;
    }
}

auto held_cascades::make_input(const cascade_light_space& light, const camera& cam) const -> cascade_placement_input
{
    cascade_placement_input input{settings_};
    // The camera's place comes from its inverse view relative to itself, moved by where it is from the origin: small numbers
    // anywhere in the world.
    math::mat4 view_inverse = cam.get_view_inverse_relative().get_matrix();
    view_inverse[3] = math::vec4(cam.get_position() - origin_, 1.0f);
    bx::mtxMul(input.camera_to_light, math::value_ptr(view_inverse), math::value_ptr(light.view));
    std::copy(std::begin(light.origin), std::end(light.origin), std::begin(input.origin_light));
    return input;
}

auto held_cascades::get_fits(const placed_cascades& now, const camera& cam, bool keeps_maps) const -> held_fits
{
    held_fits fits;
    for(std::uint32_t index = 0; index < now.placement.count; ++index)
    {
        auto& fit = fits[index];
        fit.placed = now.placement.crops[index];
        const double allowed_turn = keeps_maps ? get_allowed_turn(fit.placed, settings_) : 0.0;
        fit.holds_view = keeps_maps && turn_ * cascade_least_turns <= allowed_turn;
        if(count_ == 0)
        {
            continue;
        }
        const held_cascade& cascade = cascades_[index];
        const bool is_turned = cascade.light.direction != now.light.direction;
        if(is_turned)
        {
            place_cascade_again(fit.placed, make_input(cascade.light, cam), index + 1 == now.placement.count);
        }
        fit.left = std::min(get_turn_left(cascade.light, now.light, allowed_turn), get_slack_left(cascade.crop, fit.placed, settings_));
        const bool has_view = cascade.seen.find() != nullptr;
        if(has_view && !cascade.seen.serves(cam))
        {
            fit.left = -1.0;
        }
        // Once the light stands still, its shadows are to lie where it puts them.
        if((is_turned && turn_ == 0.0) || (fit.holds_view && !has_view))
        {
            fit.left = std::min(fit.left, 0.0);
        }
    }
    return fits;
}

auto held_cascades::find_due(const held_fits& fits, std::uint32_t count) -> std::uint32_t
{
    std::uint32_t due = 0;
    std::uint32_t early = 0;
    double least_left = cascade_early_share;
    for(std::uint32_t index = 0; index < count; ++index)
    {
        const double left = fits[index].left;
        due |= left < 0.0 ? 1u << index : 0u;
        if(left < least_left)
        {
            early = 1u << index;
            least_left = left;
        }
    }
    return due != 0u ? due : early;
}

auto held_cascades::is_left_out_due(std::uint32_t index) const -> bool
{
    if(index == 0)
    {
        return false;
    }
    const held_cascade& cascade = cascades_[index];
    const held_cascade& nearer = cascades_[index - 1];
    return !lies_in(turn_box(cascade.left_out, cascade.light, nearer.light), get_receiver_box(nearer.crop, settings_.far_plane));
}

void held_cascades::renew(std::uint32_t index, const placed_cascades& now, const held_fit& fit, const camera& cam)
{
    auto& cascade = cascades_[index];
    const cascade_crop last = std::exchange(cascade.crop, now.placement.crops[index]);
    cascade.light = now.light;
    if(count_ != 0)
    {
        lead_camera(cascade.crop, last, fit.placed, now.input);
    }
    cascade.left_out = {};
    if(index > 0)
    {
        const held_cascade& nearer = cascades_[index - 1];
        cascade.left_out = turn_box(get_left_out(nearer.crop, settings_), nearer.light, cascade.light);
    }
    cascade.seen.reset();
    if(fit.holds_view)
    {
        cascade.seen.hold(cam, settings_.far_plane * cascade_view_margin);
    }
    cascade.serial = ++serial_;
}

} // namespace shadow
} // namespace unravel
