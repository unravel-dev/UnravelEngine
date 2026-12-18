#pragma once
#include "inspector.h"

#include <engine/rendering/ecs/components/camera_component.h>

#include <cstdint>

namespace unravel
{

/**
 * @brief A camera's rows, with what their values do at the row: a Target that is no Render Texture, and a screen
 * camera the screen does not show.
 */
struct inspector_camera_component : public crtp_meta_type<inspector_camera_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_camera_component, camera_component)

/// A drag on the picture of the screen a Viewport Rect is edited on: what it took and where it started.
struct viewport_rect_drag
{
    /// The picture's item; 0 while no drag runs.
    ImGuiID id{};
    /// The edges the drag takes (viewport_rect_parts in the inspector): one, two at a corner, or all four to move.
    std::uint8_t part{};
    /// The rect when the drag started.
    viewport_rect start{};
    /// The guides the dragged edges snap to, as shares of the screen; negative for none.
    float snapped_x{-1.0f};
    float snapped_y{-1.0f};
};

/**
 * @brief A Viewport Rect drawn on a picture of the screen, over the scene's other screen cameras: dragged to move it,
 * its edges and corners dragged to size it, its edges snapping to the screen's halves, thirds and quarters and to the
 * other cameras' edges. Its four numbers sit under the picture, with its pixels and a menu of common layouts.
 */
struct inspector_viewport_rect : public crtp_meta_type<inspector_viewport_rect, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;

private:
    viewport_rect_drag drag_;
};

REFLECT_INSPECTOR_INLINE(inspector_viewport_rect, viewport_rect)

} // namespace unravel
