#include "viewport_image.h"

#include <engine/rendering/camera.h>

namespace unravel
{

viewport_image::viewport_image(const camera& cam, const ImRect& rect)
    : viewport_image(cam.get_viewport_size(), rect)
{
}

viewport_image::viewport_image(const usize32_t& view_size, const ImRect& rect)
    : rect_(rect)
    , view_size_(float(view_size.width), float(view_size.height))
{
}

auto viewport_image::get_rect() const -> const ImRect&
{
    return rect_;
}

auto viewport_image::is_valid() const -> bool
{
    return rect_.GetWidth() > 0.0f && rect_.GetHeight() > 0.0f && view_size_.x > 0.0f && view_size_.y > 0.0f;
}

auto viewport_image::contains(const ImVec2& window_point) const -> bool
{
    return rect_.Contains(window_point);
}

auto viewport_image::to_view(const ImVec2& window_point) const -> math::vec2
{
    if(!is_valid())
    {
        return {};
    }
    return {(window_point.x - rect_.Min.x) * view_size_.x / rect_.GetWidth(),
            (window_point.y - rect_.Min.y) * view_size_.y / rect_.GetHeight()};
}

auto viewport_image::to_window(const math::vec2& view_point) const -> ImVec2
{
    if(!is_valid())
    {
        return rect_.Min;
    }
    return {rect_.Min.x + view_point.x * rect_.GetWidth() / view_size_.x,
            rect_.Min.y + view_point.y * rect_.GetHeight() / view_size_.y};
}

auto viewport_image::get_mouse_in_view() const -> math::vec2
{
    return to_view(ImGui::GetMousePos());
}

auto viewport_image::world_to_window(const camera& cam, const math::vec3& point) const -> hpp::optional<ImVec2>
{
    if(!is_valid() || cam.world_to_view_depth(point) <= 0.0f)
    {
        return hpp::nullopt;
    }
    const math::vec3 view_point = cam.world_to_viewport(point);
    return to_window({view_point.x, view_point.y});
}

} // namespace unravel
