#pragma once
#include "gizmo.h"

#include <engine/physics/ecs/components/destructible_component.h>

#include <memory>
#include <vector>

namespace unravel
{

/**
 * @brief Destructible: with Bottom anchors, the band within which its pieces hold; and its bonds, each a line between
 *        the centres of mass of the two pieces it joins. While playing the lines follow the parts and take the bond's
 *        health, green whole to red near breaking; broken bonds are not drawn.
 */
struct gizmo_destructible_component : public gizmo
{
    void draw(rtti::context& ctx, entt::meta_any& var, const camera& cam, gfx::dd_raii& dd, dd_2d_raii& dd_2d) override;
    void draw_billboard(rtti::context& ctx, entt::meta_any& var, const camera& cam, gfx::dd_raii& dd) override;

private:
    /// The height of the lowest point of @p asset's pieces where @p frame places it, which the anchor band starts
    /// from. Worked out again only when the asset or the frame changes.
    auto get_lowest_height(const std::shared_ptr<destructible>& asset, const destructible_frame& frame) -> float;

    /// The asset and frame the lowest height was last worked out for, and what it was.
    std::weak_ptr<destructible> lowest_asset_;
    destructible_frame lowest_frame_;
    float lowest_height_{0.0f};
    /// Each piece's lowest height, kept so a new frame fills it without allocating.
    std::vector<float> piece_lowest_heights_;
};

GIZMO_REFLECT(gizmo_destructible_component, destructible_component)

} // namespace unravel
