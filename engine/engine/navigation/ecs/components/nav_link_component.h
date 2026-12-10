#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>
#include <engine/navigation/nav_settings.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/**
 * @brief Joins two places of the navigation mesh that walking does not: a gap to jump, a ledge to drop off, a ladder,
 * a door, a teleporter.
 *
 * The tile its start lies in adds it when it is built, so placing or moving a link builds that tile again; its end
 * lands in that tile or a neighbouring one. Turning it off and on changes the mesh in place, with no build. Agents that
 * reach it cross it the way Traversal says; at a Custom link the agent waits for its script.
 */
class ENGINE_EXPORT nav_link_component : public component_crtp<nav_link_component, owned_component>
{
public:
    /// The ends, in the entity's space.
    math::vec3 start{0.0f, 0.0f, 0.0f};
    math::vec3 end{0.0f, 0.0f, 2.0f};
    /// Across, in metres: 0 joins two points, wider joins two edges.
    float width{0.0f};
    /// Whether agents cross it from the end back to the start too.
    bool two_way{true};
    nav_link_traversal traversal{nav_link_traversal::walk};
    /// What crossing it costs, as the area's cost.
    nav_area_ref area{nav_area::jump};
    /// Whether agents may cross it.
    bool enabled{true};
};

} // namespace unravel
