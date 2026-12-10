#pragma once

#include <context/context.hpp>
#include <engine/navigation/nav_volume_build.h>

#include <entt/entity/fwd.hpp>

#include <string>
#include <vector>

namespace unravel
{
class scene;

/// The project's agent types and tile size, as the world takes them: one default agent type when the list is empty.
struct nav_project_settings
{
    std::vector<nav_agent_type> agent_types;
    float tile_size = NAV_DEFAULT_TILE_SIZE;
    /// What a metre of each area costs, by area.
    std::vector<float> area_costs;
};

/// The project's agent types, tile size and area costs from its Navigation settings.
auto get_nav_project_settings(rtti::context& ctx) -> nav_project_settings;

/// What Fit to Scene did.
struct nav_fit_outcome
{
    bool is_fitted = false;
    nav_volume_fit fit;
    /// A sentence for the user: what the volume covers now, or why it was not fitted.
    std::string message;
};

/// Fits @p volume's box to the scene's geometry it reads, as one undo step: whole tiles across, the agent types' height
/// above the highest ground.
auto fit_nav_volume_to_scene(rtti::context& ctx, entt::handle volume) -> nav_fit_outcome;

/**
 * @brief Makes an entity with a Nav Mesh Volume fitted to the scene in @p scn, at the origin with its default size when
 * the scene has nothing to fit to. Run it inside an undo step that records created entities.
 */
auto create_fitted_nav_volume(rtti::context& ctx, scene& scn) -> entt::handle;

/// Adds a fitted Nav Mesh Volume to the active scene as one undo step, and selects it.
void queue_create_fitted_nav_volume(rtti::context& ctx);

/// The traversal a link from @p start to @p end most likely is: Drop down more than a meter, Climb up more than a meter,
/// Jump across more than a meter, and Walk otherwise.
auto guess_nav_link_traversal(const math::vec3& start, const math::vec3& end) -> nav_link_traversal;

/**
 * @brief Makes an entity with a Nav Link from @p start to @p end, in world space, in @p scn: the entity stands at the
 * start, and a Drop goes one way. Run it inside an undo step that records created entities.
 */
auto create_nav_link(scene& scn, const math::vec3& start, const math::vec3& end) -> entt::handle;

/// Adds a Nav Link from @p start to @p end to the active scene as one undo step, and selects it.
void queue_create_nav_link(rtti::context& ctx, const math::vec3& start, const math::vec3& end);

/// The height the tallest agent type needs above the highest ground.
auto get_nav_fit_headroom(rtti::context& ctx) -> float;

} // namespace unravel
