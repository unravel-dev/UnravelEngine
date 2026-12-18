#pragma once
#include <editor/imgui/integration/imgui.h>

#include <hpp/optional.hpp>
#include <imgui/imgui_internal.h>
#include <math/math.h>

namespace unravel
{
class camera;

/**
 * @brief Where a camera's view is shown in the editor window, and the one way points cross between the two.
 *
 * A camera takes and returns screen points in pixels of its own viewport, from its top left corner
 * (camera::viewport_to_ray, camera::world_to_viewport). The view's image sits somewhere in the editor window and can
 * show the viewport scaled: a forced render size gives the camera more pixels than the image has. Every point that
 * goes from the window (the mouse, a selection rectangle) to the camera, or from the camera to the window (a handle,
 * a label drawn with ImGui), goes through to_view or to_window.
 */
class viewport_image
{
public:
    viewport_image() = default;
    /// The image @p rect, in window pixels, showing @p cam's viewport.
    viewport_image(const camera& cam, const ImRect& rect);
    /// The image @p rect, in window pixels, showing a view of @p view_size pixels: a game's screen of several cameras.
    viewport_image(const usize32_t& view_size, const ImRect& rect);

    /// The image's rectangle in the editor window.
    auto get_rect() const -> const ImRect&;
    /// Whether the image and the camera's viewport both have a size: before that no point maps.
    auto is_valid() const -> bool;
    /// Whether @p window_point is on the image.
    auto contains(const ImVec2& window_point) const -> bool;

    /// @p window_point of the editor window as a point of the camera's viewport.
    auto to_view(const ImVec2& window_point) const -> math::vec2;
    /// @p view_point of the camera's viewport as a point of the editor window.
    auto to_window(const math::vec2& view_point) const -> ImVec2;
    /// The mouse as a point of the camera's viewport.
    auto get_mouse_in_view() const -> math::vec2;
    /// Where world @p point shows in the editor window through @p cam; none at or behind the eye.
    auto world_to_window(const camera& cam, const math::vec3& point) const -> hpp::optional<ImVec2>;

private:
    ImRect rect_{};
    /// The size of the camera's viewport, in its pixels.
    ImVec2 view_size_{};
};

} // namespace unravel
