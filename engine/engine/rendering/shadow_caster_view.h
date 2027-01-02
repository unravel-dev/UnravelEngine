#pragma once

#include <engine/engine_export.h>
#include <engine/rendering/raster_tiles.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/// Every shadow view is a candidate (compute_shadow_view_mask).
constexpr uint8_t ALL_SHADOW_VIEWS = 0xFF;

/// What decides which casters are drawn into one view of a light's maps.
struct ENGINE_EXPORT shadow_caster_view
{
    /// What the view's map holds.
    const math::frustum* frustum{nullptr};
    /// A caster that lies whole in this is left out: no receiver of the view reads it. For a cascade, what it leaves to the one
    /// before it (shadow::held_cascade). Null leaves out none.
    const math::frustum* left_out{nullptr};
    /// For a cascade, the camera's view that a caster's shadow is to reach; null accepts every caster.
    const math::frustum* seen{nullptr};
    /// The unit direction that the shadow falls in, and how far along it: the Shadow Distance.
    math::vec3 light_direction{};
    float shadow_distance{};
    /// The part of the map that is drawn, for a cascade: a caster beside it is left out. Null draws all of it.
    const raster_part* part{nullptr};

    /// Whether the map takes a caster with @p bounds, a world box or sphere, wherever its shadow falls.
    template<typename Bounds>
    auto takes(const Bounds& bounds) const -> bool
    {
        return classify(*frustum, bounds) != math::volume_query::outside &&
               (left_out == nullptr || classify(*left_out, bounds) != math::volume_query::inside) &&
               (part == nullptr || part->touches(bounds));
    }

    /**
     * @brief Whether the shadow of a caster with the bounds @p world_bounds can land anywhere in @ref seen.
     *
     * A directional light's rays are parallel, so its shadow stays within its bounds swept along them. The map cannot turn it down
     * itself: its depth range spans the Shadow Distance in both directions, so that a caster between the sun and a receiver is in
     * it, and would take everything along the light.
     *
     * The rays of a point or spot light diverge, so its views name no seen one: what it lights bounds its casters instead.
     */
    auto is_shadow_seen(const math::bbox& world_bounds) const -> bool;

private:
    static auto classify(const math::frustum& volume, const math::bbox& box) -> math::volume_query
    {
        return volume.classify_aabb(box);
    }
    static auto classify(const math::frustum& volume, const math::bsphere& sphere) -> math::volume_query
    {
        return volume.classify_sphere(sphere);
    }
};

/**
 * @brief Picks the shadow views a caster's bounds have to be drawn into, one bit per view
 * (spot: 1 view, point: the 4 tetrahedron faces, directional: the cascades, nearest first).
 *
 * A view gets its bit when its map takes the bounds (shadow_caster_view::takes) and their shadow
 * can reach the camera's view. A cascade leaves out what lies whole in the one before it: the
 * lighting shader reads the smallest cascade whose crop holds the receiver inside its edge band
 * (fs_pbr_lighting.sh, CalculateShadowTerms). The model level and the submesh level of the shadow
 * submit both go through here, and the cells of plants.
 *
 * @param views The light's views, @p view_count of them, nearest cascade first.
 * @param world_bounds World AABB of the caster (a whole model, or one submesh instance).
 * @param light_bounds The sphere around what a point or spot light lights, which its rays stay in: a caster that lies outside of
 *                     it has nothing to shadow. Null accepts every caster.
 * @param candidate_mask Views to consider at all; the others stay cleared. For a submesh pass
 *                       the mask of its model: bounds inside the model's reach no view that the
 *                       model does not.
 * @return Bit ii set = draw the caster into view ii. Zero = it reaches no view.
 */
ENGINE_EXPORT auto compute_shadow_view_mask(const shadow_caster_view* views,
                              uint8_t view_count,
                              const math::bbox& world_bounds,
                              const math::bsphere* light_bounds = nullptr,
                              uint8_t candidate_mask = ALL_SHADOW_VIEWS) -> uint8_t;

/**
 * @brief Whether compute_shadow_view_mask gives every box inside @p world_bounds the mask @p view_mask it gave those: they
 *        are in one view, whole in it, in the one seen and in @p light_bounds, and clear of what it leaves out, and its map is
 *        drawn whole. The submeshes of such a caster need no test of their own.
 */
ENGINE_EXPORT auto holds_shadow_view_mask(const shadow_caster_view* views,
                            uint8_t view_mask,
                            const math::bbox& world_bounds,
                            const math::bsphere* light_bounds) -> bool;

} // namespace unravel
