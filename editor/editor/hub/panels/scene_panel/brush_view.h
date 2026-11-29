#pragma once

#include <editor/editing/editing_manager.h>
#include <editor/imgui/integration/imgui.h>

#include <entt/entity/handle.hpp>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <functional>

namespace unravel
{

class camera;
class terrain_component;

/**
 * @brief What the Scene view's brush tools share (the terrain tool and the foliage tool): the ray under the mouse, the
 * brush's ring laid on the ground, and [ and ] to resize it.
 */
namespace brush_view
{

/// The farthest a brush finds the ground under the mouse, in metres.
constexpr float MAX_RAY_DISTANCE = 100000.0f;

/// The one entity selected when it has a @p Component; empty for none, for several, or for another kind of selection.
template<typename Component>
auto find_selected(editing_manager& em) -> entt::handle
{
    const auto selections = em.try_get_selections_as<entt::handle>();
    const bool is_one_entity = selections.size() == 1 && selections.front() != nullptr && selections.front()->valid();
    if(!is_one_entity || !selections.front()->template all_of<Component>())
    {
        return {};
    }
    return *selections.front();
}

/// @p point of @p camera's viewport as the point of the image showing it, which a forced render size can scale.
auto viewport_to_image(const camera& camera, const ImRect& image, const math::vec3& point) -> ImVec2;

/// The ray @p camera casts through the mouse over @p image; false when the mouse is off the image.
auto get_mouse_ray(const camera& camera, const ImRect& image, math::vec3& start, math::vec3& direction) -> bool;

/// The world point where a ray from @p start along unit @p direction meets @p terrain; none before its bake or off it.
auto raycast_terrain(const terrain_component& terrain, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>;

/// The nearest point where a ray from @p start along @p direction meets an active, baked terrain of @p registry.
auto raycast_terrains(entt::registry& registry, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>;

/**
 * @brief Draws a ring of @p radius metres around world @p point, each of its points laid on the ground @p ground gives
 * at its x and z (its own height where there is none), into the current window's draw list.
 */
void draw_ring(const camera& camera,
               const ImRect& image,
               const std::function<hpp::optional<float>(const math::vec3&)>& ground,
               const math::vec3& point,
               float radius,
               ImU32 color);

/// Makes @p radius smaller or larger with [ and ], within @p min and @p max.
void resize_with_keys(float& radius, float min, float max);

} // namespace brush_view
} // namespace unravel
