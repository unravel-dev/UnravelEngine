#include "brush_view.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/camera.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <entt/entity/registry.hpp>

#include <array>
#include <cmath>

namespace unravel
{
namespace brush_view
{

namespace
{
/// Points around a brush's ring.
constexpr int BRUSH_RING_POINTS = 48;
/// The radius a press of [ or ] scales a brush's by.
constexpr float BRUSH_RADIUS_STEP = 1.25f;
} // namespace

auto viewport_to_image(const camera& camera, const ImRect& image, const math::vec3& point) -> ImVec2
{
    const auto& viewport = camera.get_viewport_size();
    return {image.Min.x + (point.x - image.Min.x) * image.GetWidth() / float(viewport.width),
            image.Min.y + (point.y - image.Min.y) * image.GetHeight() / float(viewport.height)};
}

auto get_mouse_ray(const camera& camera, const ImRect& image, math::vec3& start, math::vec3& direction) -> bool
{
    const ImVec2 mouse = ImGui::GetMousePos();
    if(!image.Contains(mouse) || image.GetWidth() <= 0.0f || image.GetHeight() <= 0.0f)
    {
        return false;
    }
    const auto& viewport = camera.get_viewport_size();
    const math::vec2 viewport_point(image.Min.x + (mouse.x - image.Min.x) * float(viewport.width) / image.GetWidth(),
                                    image.Min.y + (mouse.y - image.Min.y) * float(viewport.height) / image.GetHeight());
    if(!camera.viewport_to_ray(viewport_point, start, direction))
    {
        return false;
    }
    direction = math::normalize(direction);
    return true;
}

auto raycast_terrain(const terrain_component& terrain, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>
{
    const auto& data = terrain.get_data();
    if(!data)
    {
        return hpp::nullopt;
    }
    const math::vec3 origin = terrain.get_origin();
    const auto hit = data->raycast(start - origin, direction, MAX_RAY_DISTANCE);
    if(!hit)
    {
        return hpp::nullopt;
    }
    return hit->position + origin;
}

auto raycast_terrains(entt::registry& registry, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>
{
    hpp::optional<math::vec3> nearest;
    float nearest_distance = 0.0f;
    registry.view<terrain_component, active_component>().each(
        [&](auto /*entity*/, const terrain_component& terrain, auto&& /*active*/)
        {
            const auto hit = raycast_terrain(terrain, start, direction);
            if(!hit)
            {
                return;
            }
            const math::vec3 point = *hit;
            const float distance = math::length(point - start);
            if(!nearest || distance < nearest_distance)
            {
                nearest = point;
                nearest_distance = distance;
            }
        });
    return nearest;
}

void draw_ring(const camera& camera,
               const ImRect& image,
               const std::function<hpp::optional<float>(const math::vec3&)>& ground,
               const math::vec3& point,
               float radius,
               ImU32 color)
{
    std::array<ImVec2, BRUSH_RING_POINTS> ring{};
    int count = 0;
    for(int i = 0; i < BRUSH_RING_POINTS; ++i)
    {
        const float angle = float(i) / float(BRUSH_RING_POINTS) * math::two_pi<float>();
        math::vec3 around = point + math::vec3(std::cos(angle), 0.0f, std::sin(angle)) * radius;
        around.y = ground ? ground(around).value_or(point.y) : point.y;
        if(camera.world_to_view_depth(around) <= 0.0f)
        {
            continue;
        }
        ring[size_t(count++)] = viewport_to_image(camera, image, camera.world_to_viewport(around));
    }
    if(count < 3)
    {
        return;
    }
    auto* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddPolyline(ring.data(), count, color, ImDrawFlags_Closed, 2.0f);
    draw_list->AddCircleFilled(viewport_to_image(camera, image, camera.world_to_viewport(point)), 3.0f, color);
}

void resize_with_keys(float& radius, float min, float max)
{
    if(ImGui::IsKeyPressed(ImGuiKey_LeftBracket))
    {
        radius = std::max(radius / BRUSH_RADIUS_STEP, min);
    }
    if(ImGui::IsKeyPressed(ImGuiKey_RightBracket))
    {
        radius = std::min(radius * BRUSH_RADIUS_STEP, max);
    }
}

} // namespace brush_view
} // namespace unravel
