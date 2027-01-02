#include "shadow_caster_view.h"

#include <bx/math.h>

namespace unravel
{

auto shadow_caster_view::is_shadow_seen(const math::bbox& world_bounds) const -> bool
{
    if(seen == nullptr)
    {
        return true;
    }
    // The sweep covers the caster's extent: its radius more lets one just outside the range count.
    return seen->test_swept_aabb(world_bounds, light_direction, shadow_distance + math::length(world_bounds.get_extents()));
}

auto compute_shadow_view_mask(const shadow_caster_view* views,
                              uint8_t view_count,
                              const math::bbox& world_bounds,
                              const math::bsphere* light_bounds,
                              uint8_t candidate_mask) -> uint8_t
{
    if(light_bounds != nullptr && !world_bounds.intersect(*light_bounds))
    {
        return 0u;
    }

    uint8_t view_mask = 0u;
    for(uint8_t ii = 0; ii < view_count; ++ii)
    {
        const auto view_bit = uint8_t(1u << ii);
        const auto& view = views[ii];
        if((candidate_mask & view_bit) != 0u && view.takes(world_bounds) && view.is_shadow_seen(world_bounds))
        {
            view_mask |= view_bit;
        }
    }
    return view_mask;
}

auto holds_shadow_view_mask(const shadow_caster_view* views,
                            uint8_t view_mask,
                            const math::bbox& world_bounds,
                            const math::bsphere* light_bounds) -> bool
{
    if(bx::countBits(uint32_t(view_mask)) != 1)
    {
        return false;
    }
    const auto& view = views[bx::countTrailingZeros(uint32_t(view_mask))];
    return view.part == nullptr && view.frustum->classify_aabb(world_bounds) == math::volume_query::inside &&
           (view.seen == nullptr || view.seen->classify_aabb(world_bounds) == math::volume_query::inside) &&
           (view.left_out == nullptr || view.left_out->classify_aabb(world_bounds) == math::volume_query::outside) &&
           (light_bounds == nullptr || world_bounds.is_inside(*light_bounds));
}

} // namespace unravel
