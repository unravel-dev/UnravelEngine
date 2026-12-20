#pragma once

#include <engine/engine_export.h>

#include <context/context.hpp>
#include <entt/entity/fwd.hpp>
#include <math/math.h>

namespace unravel
{
class physics_backend;
struct destructible_frame;

/**
 * @brief How destructibles break while a scene plays. The physics system runs these around its fixed steps; the
 *        backend only makes bodies for the islands the run-time state holds.
 *
 * Damage waits on the component until the end of a step: hits the step reported, scripts' damage, explosions. It
 * breaks bonds, the islands that lost their hold split off and get bodies at once, moving as the part they left.
 * Broken-off parts that rest or grow old shrink away; past the project's debris budget the oldest go first. An object
 * that broke is drawn as its pieces, each where its island is. A backend that does not break destructibles
 * (physics_backend::breaks_destructibles) keeps each whole: the steps and explosions leave them alone.
 */
namespace destruction
{
/// Where the destructible on @p owner stands: its entity's world position, turn and scale (each axis kept above zero).
/// False without a transform.
ENGINE_EXPORT auto get_object_frame(entt::handle owner, destructible_frame& frame) -> bool;

/**
 * @brief Before a step's bodies are synced: an object that nothing holds gets its run-time state, so it falls as one
 *        body, and a repaired object is made whole again.
 */
ENGINE_EXPORT void begin_step(rtti::context& ctx, entt::registry& registry, const physics_backend& backend);

/**
 * @brief After a step: the damage queued on every destructible breaks bonds, islands split off with bodies of their
 *        own, the bodies whose pushes broke parts off a held object move on with them, and broken-off parts age, rest
 *        and are cleared within the debris budget.
 */
ENGINE_EXPORT void end_step(rtti::context& ctx, entt::registry& registry, physics_backend& backend, float step_seconds);

/**
 * @brief Each playing frame after the steps: places the entity of an object that falls as one body, draws broken
 *        objects as their pieces between the steps, shrinks cleared parts, and raises break events and effects.
 */
ENGINE_EXPORT void show(rtti::context& ctx, entt::registry& registry, float step_fraction, float frame_seconds);

/**
 * @brief Damages the destructibles an explosion reaches at once. The parts it breaks off a held object fly away from
 *        @p center with its impulse per area on the faces they show it; run it after the backend's push, which they
 *        take no part in. Reaches full strength within @p radius meters, fading to nothing over @p falloff meters more.
 */
ENGINE_EXPORT void explode(rtti::context& ctx,
                           entt::registry& registry,
                           physics_backend& backend,
                           const math::vec3& center,
                           float radius,
                           float falloff,
                           float impulse_per_area,
                           int layer_mask);

/// When play ends: every destructible is drawn whole, and the meshes broken objects drew are released.
ENGINE_EXPORT void end_play(rtti::context& ctx, entt::registry& registry);

/**
 * @brief Edit mode: draws the destructible on @p entity as its pieces pushed apart from its middle, each moved by
 *        @p spread times its distance from it, and whole again at 0. Nothing is saved; the first playing frame draws
 *        the object whole again. Returns whether the pieces are shown: the asset is loaded and the entity has a model.
 */
ENGINE_EXPORT auto show_exploded(rtti::context& ctx, entt::handle entity, float spread) -> bool;

} // namespace destruction
} // namespace unravel
