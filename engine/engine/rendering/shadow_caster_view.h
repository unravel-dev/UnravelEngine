#pragma once

#include <engine/engine_export.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/// Every shadow view is a candidate (compute_shadow_view_mask).
constexpr uint8_t ALL_SHADOW_VIEWS = 0xFF;

/**
 * @brief Whether a caster's shadow can land anywhere the view can see.
 *
 * A directional light's rays are parallel, so the volume a caster's shadow can ever occupy is
 * its bounds swept along the light direction. If that volume misses the view frustum, nothing
 * the caster shadows is on screen and it can be left out of the cascade.
 *
 * The cascades cannot make this call themselves: their light-space depth range spans the whole
 * shadow distance in BOTH directions (shadow.cpp builds the base ortho as -far .. +far) so that
 * a caster between the sun and a receiver is still in the map. That depth range accepts
 * everything within the shadow distance along the light axis, which is why a scene looked away
 * from still rasterises all of its geometry without this gate.
 *
 * A point or spot light has no such test, its rays diverge, so there is no single sweep direction.
 * Every ray from it to what it lights stays inside the sphere of its reach instead: a caster wholly
 * outside has nothing to shadow.
 *
 * Default-constructed (no sphere) it accepts everything for a shadow view that names no seen one.
 */
struct ENGINE_EXPORT shadow_reach
{
    /// The sphere around what a point or spot light lights; null accepts every caster.
    const math::bsphere* light_bounds{nullptr};
    /// Unit direction the light TRAVELS (test_swept_aabb needs it normalized).
    math::vec3 light_direction{};
    /// How far along the light a shadow is still within the shadow range.
    float max_distance{};

    /// Whether the shadow of a caster with the bounds @p world_bounds can fall on something in @p view; on null always.
    auto can_reach_view(const math::frustum* view, const math::bbox& world_bounds) const -> bool;
};

/// What decides which casters are drawn into one view of a light's maps.
struct shadow_caster_view
{
    /// What the view's map holds.
    const math::frustum* frustum{nullptr};
    /// A caster that lies whole in this is left out: no receiver of the view reads it. For a cascade, what it leaves to the one
    /// before it (shadow::held_cascade). Null leaves out none.
    const math::frustum* left_out{nullptr};
    /// The camera's view that a caster's shadow is to reach; null accepts every caster.
    const math::frustum* seen{nullptr};

    /// Whether the map takes a caster with @p bounds, a world box or sphere, wherever its shadow falls.
    template<typename Bounds>
    auto takes(const Bounds& bounds) const -> bool
    {
        return classify(*frustum, bounds) != math::volume_query::outside &&
               (left_out == nullptr || classify(*left_out, bounds) != math::volume_query::inside);
    }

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
 * @param reach Rejects the caster outright when the light does not reach it, and tells how its
 *              shadow falls.
 * @param candidate_mask Views to consider at all; the others stay cleared. For a submesh pass
 *                       the mask of its model: bounds inside the model's reach no view that the
 *                       model does not.
 * @return Bit ii set = draw the caster into view ii. Zero = it reaches no view.
 */
ENGINE_EXPORT auto compute_shadow_view_mask(const shadow_caster_view* views,
                              uint8_t view_count,
                              const math::bbox& world_bounds,
                              const shadow_reach& reach = {},
                              uint8_t candidate_mask = ALL_SHADOW_VIEWS) -> uint8_t;

/**
 * @brief Whether compute_shadow_view_mask gives every box inside @p world_bounds the mask @p view_mask it gave those: they
 *        are in one view, whole in it and in what @p reach asks for, and clear of what it leaves out. The submeshes of
 *        such a caster need no test of their own.
 */
ENGINE_EXPORT auto holds_shadow_view_mask(const shadow_caster_view* views,
                            uint8_t view_mask,
                            const math::bbox& world_bounds,
                            const shadow_reach& reach) -> bool;

} // namespace unravel
