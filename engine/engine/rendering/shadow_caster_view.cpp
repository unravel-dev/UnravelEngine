#include "shadow_caster_view.h"

#include <bx/math.h>

namespace unravel
{

auto shadow_reach::can_reach_view(const math::frustum* view, const math::bbox& world_bounds) const -> bool
{
    if(view == nullptr)
    {
        return true;
    }
    // The sweep already covers the caster's extent; the radius is the margin the model-level
    // test has always carried, kept so a caster just outside the range still counts.
    const float sweep_distance = max_distance + math::length(world_bounds.get_extents());
    return view->test_swept_aabb(world_bounds, light_direction, sweep_distance);
}

auto compute_shadow_view_mask(const shadow_caster_view* views,
                              uint8_t view_count,
                              const math::bbox& world_bounds,
                              const shadow_reach& reach,
                              uint8_t candidate_mask) -> uint8_t
{
    if(reach.light_bounds != nullptr && !world_bounds.intersect(*reach.light_bounds))
    {
        return 0u;
    }

    uint8_t view_mask = 0u;
    for(uint8_t ii = 0; ii < view_count; ++ii)
    {
        const auto view_bit = uint8_t(1u << ii);
        const auto& view = views[ii];
        const bool is_taken = (candidate_mask & view_bit) != 0u && view.takes(world_bounds);
        if(is_taken && reach.can_reach_view(view.seen, world_bounds))
        {
            view_mask |= view_bit;
        }
    }
    return view_mask;
}

auto holds_shadow_view_mask(const shadow_caster_view* views,
                            uint8_t view_mask,
                            const math::bbox& world_bounds,
                            const shadow_reach& reach) -> bool
{
    if(bx::countBits(uint32_t(view_mask)) != 1)
    {
        return false;
    }
    const auto& view = views[bx::countTrailingZeros(uint32_t(view_mask))];
    return view.frustum->classify_aabb(world_bounds) == math::volume_query::inside &&
           (view.seen == nullptr || view.seen->classify_aabb(world_bounds) == math::volume_query::inside) &&
           (view.left_out == nullptr || view.left_out->classify_aabb(world_bounds) == math::volume_query::outside) &&
           (reach.light_bounds == nullptr || world_bounds.is_inside(*reach.light_bounds));
}

} // namespace unravel
