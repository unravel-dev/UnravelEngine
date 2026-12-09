#include "nav_mesh_volume_component.h"

#include <engine/ecs/components/transform_component.h>

namespace unravel
{

auto nav_mesh_volume_component::get_world_bounds(const transform_component& transform) const -> math::bbox
{
    const math::vec3 center = math::vec3(transform.get_position_global());
    const math::vec3 half = math::abs(size) * math::abs(transform.get_scale_global()) * 0.5f;
    return math::bbox(center - half, center + half);
}

} // namespace unravel
