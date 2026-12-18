#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/layers/layer_mask.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/systems/camera_system.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/render_texture.h>

namespace unravel
{
namespace
{

auto internal_m2n_camera_get_fov(entt::entity id) -> float
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_fov();
    }
    return 0.0f;
}

void internal_m2n_camera_set_fov(entt::entity id, float fov)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_fov(fov);
    }
}

auto internal_m2n_camera_get_near_clip(entt::entity id) -> float
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_near_clip();
    }
    return 0.0f;
}

void internal_m2n_camera_set_near_clip(entt::entity id, float distance)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_near_clip(distance);
    }
}

auto internal_m2n_camera_get_far_clip(entt::entity id) -> float
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_far_clip();
    }
    return 0.0f;
}

void internal_m2n_camera_set_far_clip(entt::entity id, float distance)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_far_clip(distance);
    }
}

auto internal_m2n_camera_get_projection_mode(entt::entity id) -> uint32_t
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return static_cast<uint32_t>(comp->get_projection_mode());
    }
    return static_cast<uint32_t>(projection_mode::perspective);
}

void internal_m2n_camera_set_projection_mode(entt::entity id, uint32_t mode)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_projection_mode(static_cast<projection_mode>(mode));
    }
}

auto internal_m2n_camera_get_ortho_size(entt::entity id) -> float
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_ortho_size();
    }
    return 0.0f;
}

void internal_m2n_camera_set_ortho_size(entt::entity id, float size)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_ortho_size(size);
    }
}

auto internal_m2n_camera_get_include_mask(entt::entity id) -> int
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_render_include_mask().mask;
    }
    return layer_reserved::everything_layer;
}

void internal_m2n_camera_set_include_mask(entt::entity id, int mask)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        layer_mask layer{};
        layer.mask = mask;
        comp->set_render_include_mask(layer);
    }
}

auto internal_m2n_camera_get_exclude_mask(entt::entity id) -> int
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_render_exclude_mask().mask;
    }
    return layer_reserved::nothing_layer;
}

void internal_m2n_camera_set_exclude_mask(entt::entity id, int mask)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        layer_mask layer{};
        layer.mask = mask;
        comp->set_render_exclude_mask(layer);
    }
}

auto internal_m2n_camera_get_viewport_size(entt::entity id) -> math::vec2
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        const auto& size = comp->get_viewport_size();
        return {float(size.width), float(size.height)};
    }
    return {};
}

auto internal_m2n_camera_get_aspect(entt::entity id) -> float
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_camera().get_aspect_ratio();
    }
    return 0.0f;
}

/// The screen position (pixels) of a viewport position (0..1 from the top left).
auto viewport_point_to_screen(const camera& cam, const math::vec2& viewport_point) -> math::vec2
{
    const auto& size = cam.get_viewport_size();
    return {viewport_point.x * float(size.width), viewport_point.y * float(size.height)};
}

auto cast_screen_ray(const camera& cam, const math::vec2& screen_point, dotnetpp_backend::managed_interface::ray* managed_ray)
    -> bool
{
    math::vec3 ray_origin{};
    math::vec3 ray_dir{};
    if(!cam.viewport_to_ray(screen_point, ray_origin, ray_dir))
    {
        return false;
    }
    using converter = dotnet::managed_interface::converter;
    managed_ray->origin = converter::convert<math::vec3, dotnetpp_backend::managed_interface::vector3>(ray_origin);
    managed_ray->direction = converter::convert<math::vec3, dotnetpp_backend::managed_interface::vector3>(ray_dir);
    return true;
}

auto internal_m2n_camera_screen_point_to_ray(entt::entity id,
                                             const math::vec2& origin,
                                             dotnetpp_backend::managed_interface::ray* managed_ray) -> bool
{
    auto comp = safe_get_component<camera_component>(id);
    return comp && cast_screen_ray(comp->get_camera(), origin, managed_ray);
}

auto internal_m2n_camera_viewport_point_to_ray(entt::entity id,
                                               const math::vec2& viewport_point,
                                               dotnetpp_backend::managed_interface::ray* managed_ray) -> bool
{
    auto comp = safe_get_component<camera_component>(id);
    return comp && cast_screen_ray(comp->get_camera(), viewport_point_to_screen(comp->get_camera(), viewport_point), managed_ray);
}

/// Screen position (pixels) in x, y and the distance in front of the camera in z.
auto internal_m2n_camera_world_to_screen_point(entt::entity id, const math::vec3& world) -> math::vec3
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        const auto& cam = comp->get_camera();
        const auto screen = cam.world_to_viewport(world);
        return {screen.x, screen.y, cam.world_to_view_depth(world)};
    }
    return {};
}

/// Viewport position (0..1 from the top left) in x, y and the distance in front of the camera in z.
auto internal_m2n_camera_world_to_viewport_point(entt::entity id, const math::vec3& world) -> math::vec3
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        const auto& cam = comp->get_camera();
        const auto& size = cam.get_viewport_size();
        if(size.width == 0 || size.height == 0)
        {
            return {};
        }
        const auto screen = cam.world_to_viewport(world);
        return {screen.x / float(size.width), screen.y / float(size.height), cam.world_to_view_depth(world)};
    }
    return {};
}

auto internal_m2n_camera_viewport_to_world_point(entt::entity id, const math::vec3& viewport_point) -> math::vec3
{
    math::vec3 world{};
    if(auto comp = safe_get_component<camera_component>(id))
    {
        const auto& cam = comp->get_camera();
        cam.viewport_to_world_at_depth(viewport_point_to_screen(cam, {viewport_point.x, viewport_point.y}),
                                       viewport_point.z,
                                       world);
    }
    return world;
}

auto internal_m2n_camera_screen_point_to_world_2d(entt::entity id, const math::vec2& origin) -> math::vec3
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        math::vec3 world_pos{};
        const auto& frustum = comp->get_camera().get_frustum();
        bool result = comp->get_camera().viewport_to_world(origin, frustum.planes[math::volume_plane::near_plane], world_pos, false);
        if(!result)
        {
            return {};
        }
        return world_pos;
    }
    return {};
}

auto internal_m2n_camera_screen_point_to_world(entt::entity id, const math::vec3& screen_point) -> math::vec3
{
    math::vec3 world{};
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->get_camera().viewport_to_world_at_depth({screen_point.x, screen_point.y}, screen_point.z, world);
    }
    return world;
}

auto internal_m2n_camera_get_target(entt::entity id) -> hpp::uuid
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_target().uid();
    }
    return {};
}

void internal_m2n_camera_set_target(entt::entity id, const hpp::uuid& texture)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        asset_handle<gfx::texture> target;
        if(!texture.is_nil())
        {
            target = engine::context().get_cached<asset_manager>().get_asset<gfx::texture>(texture);
        }
        comp->set_target(target);
    }
}

auto internal_m2n_camera_get_rect(entt::entity id) -> script_rect
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        const auto& rect = comp->get_viewport_rect();
        return {rect.x, rect.y, rect.width, rect.height};
    }
    return {0.0f, 0.0f, 1.0f, 1.0f};
}

void internal_m2n_camera_set_rect(entt::entity id, const script_rect& rect)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_viewport_rect({rect.x, rect.y, rect.width, rect.height});
    }
}

/// The pixels the camera draws: its rect of the screen, or the whole of its Target.
auto internal_m2n_camera_get_pixel_rect(entt::entity id) -> script_rect
{
    auto comp = safe_get_component<camera_component>(id);
    if(!comp)
    {
        return {};
    }
    if(comp->has_target())
    {
        const auto& size = comp->get_viewport_size();
        return {0.0f, 0.0f, float(size.width), float(size.height)};
    }
    const auto& screen_size = engine::context().get_cached<rendering_system>().get_game_view_size();
    const auto rect = comp->get_screen_rect(screen_size);
    return {float(rect.left), float(rect.top), float(rect.width()), float(rect.height())};
}

auto internal_m2n_camera_get_order(entt::entity id) -> int32_t
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_order();
    }
    return 0;
}

void internal_m2n_camera_set_order(entt::entity id, int32_t order)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_order(order);
    }
}

auto internal_m2n_camera_get_background(entt::entity id) -> uint8_t
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return static_cast<uint8_t>(comp->get_background());
    }
    return 0;
}

void internal_m2n_camera_set_background(entt::entity id, uint8_t background)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        const bool is_known = background <= static_cast<uint8_t>(camera_background::transparent);
        comp->set_background(is_known ? camera_background(background) : camera_background::sky);
    }
}

auto internal_m2n_camera_get_background_color(entt::entity id) -> math::color
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_background_color();
    }
    return math::color::black();
}

void internal_m2n_camera_set_background_color(entt::entity id, const math::color& color)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_background_color(color);
    }
}

auto internal_m2n_camera_get_render_every(entt::entity id) -> int32_t
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        return comp->get_render_every();
    }
    return 1;
}

void internal_m2n_camera_set_render_every(entt::entity id, int32_t frames)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->set_render_every(frames);
    }
}

void internal_m2n_camera_render(entt::entity id)
{
    if(auto comp = safe_get_component<camera_component>(id))
    {
        comp->request_render();
    }
}

auto internal_m2n_camera_get_main() -> entt::entity
{
    const auto camera = find_main_camera(get_script_scene());
    return camera ? camera.entity() : entt::entity(0);
}

auto internal_m2n_render_texture_create(int32_t width, int32_t height, uint8_t image) -> hpp::uuid
{
    if(width < 1 || height < 1)
    {
        dotnet::raise_exception("System", "ArgumentException", "A render texture's width and height are 1 or more.");
        return {};
    }
    if(image > static_cast<uint8_t>(render_texture_image::scene_light))
    {
        dotnet::raise_exception("System", "ArgumentException", "A render texture's image is Final or SceneLight.");
        return {};
    }
    render_texture_desc desc{};
    desc.width = static_cast<uint32_t>(width);
    desc.height = static_cast<uint32_t>(height);
    desc.image = render_texture_image(image);
    return engine::context().get_cached<rendering_system>().create_render_texture(desc).uid();
}

void internal_m2n_render_texture_release(const hpp::uuid& uid)
{
    engine::context().get_cached<rendering_system>().release_render_texture(uid);
}

auto internal_m2n_render_texture_get_size(const hpp::uuid& uid) -> math::vec2
{
    const auto texture = engine::context().get_cached<asset_manager>().get_asset<gfx::texture>(uid).try_get();
    if(!texture || asset_handle<gfx::texture>::is_empty(texture))
    {
        return {};
    }
    const auto size = texture->get_size();
    return {float(size.width), float(size.height)};
}

} // namespace

void register_camera_component_script_bindings()
{
    APPLOG_TRACE("{}", __func__);
    auto reg = dotnet::internal_call_registry("Unravel.Core.CameraComponent");
    reg.add_internal_call("internal_m2n_camera_get_fov", script_internal_call(internal_m2n_camera_get_fov));
    reg.add_internal_call("internal_m2n_camera_set_fov", script_internal_call(internal_m2n_camera_set_fov));
    reg.add_internal_call("internal_m2n_camera_get_near_clip", script_internal_call(internal_m2n_camera_get_near_clip));
    reg.add_internal_call("internal_m2n_camera_set_near_clip", script_internal_call(internal_m2n_camera_set_near_clip));
    reg.add_internal_call("internal_m2n_camera_get_far_clip", script_internal_call(internal_m2n_camera_get_far_clip));
    reg.add_internal_call("internal_m2n_camera_set_far_clip", script_internal_call(internal_m2n_camera_set_far_clip));
    reg.add_internal_call("internal_m2n_camera_get_projection_mode",
                          script_internal_call(internal_m2n_camera_get_projection_mode));
    reg.add_internal_call("internal_m2n_camera_set_projection_mode",
                          script_internal_call(internal_m2n_camera_set_projection_mode));
    reg.add_internal_call("internal_m2n_camera_get_ortho_size",
                          script_internal_call(internal_m2n_camera_get_ortho_size));
    reg.add_internal_call("internal_m2n_camera_set_ortho_size",
                          script_internal_call(internal_m2n_camera_set_ortho_size));
    reg.add_internal_call("internal_m2n_camera_get_include_mask",
                          script_internal_call(internal_m2n_camera_get_include_mask));
    reg.add_internal_call("internal_m2n_camera_set_include_mask",
                          script_internal_call(internal_m2n_camera_set_include_mask));
    reg.add_internal_call("internal_m2n_camera_get_exclude_mask",
                          script_internal_call(internal_m2n_camera_get_exclude_mask));
    reg.add_internal_call("internal_m2n_camera_set_exclude_mask",
                          script_internal_call(internal_m2n_camera_set_exclude_mask));
    reg.add_internal_call("internal_m2n_camera_get_viewport_size",
                          script_internal_call(internal_m2n_camera_get_viewport_size));
    reg.add_internal_call("internal_m2n_camera_get_aspect", script_internal_call(internal_m2n_camera_get_aspect));
    reg.add_internal_call("internal_m2n_camera_screen_point_to_ray",
                          script_internal_call(internal_m2n_camera_screen_point_to_ray));
    reg.add_internal_call("internal_m2n_camera_screen_point_to_world_2d",
                          script_internal_call(internal_m2n_camera_screen_point_to_world_2d));
    reg.add_internal_call("internal_m2n_camera_screen_point_to_world",
                          script_internal_call(internal_m2n_camera_screen_point_to_world));
    reg.add_internal_call("internal_m2n_camera_viewport_point_to_ray",
                          script_internal_call(internal_m2n_camera_viewport_point_to_ray));
    reg.add_internal_call("internal_m2n_camera_get_target", script_internal_call(internal_m2n_camera_get_target));
    reg.add_internal_call("internal_m2n_camera_set_target", script_internal_call(internal_m2n_camera_set_target));
    reg.add_internal_call("internal_m2n_camera_get_rect", script_internal_call(internal_m2n_camera_get_rect));
    reg.add_internal_call("internal_m2n_camera_set_rect", script_internal_call(internal_m2n_camera_set_rect));
    reg.add_internal_call("internal_m2n_camera_get_pixel_rect", script_internal_call(internal_m2n_camera_get_pixel_rect));
    reg.add_internal_call("internal_m2n_camera_get_order", script_internal_call(internal_m2n_camera_get_order));
    reg.add_internal_call("internal_m2n_camera_set_order", script_internal_call(internal_m2n_camera_set_order));
    reg.add_internal_call("internal_m2n_camera_get_background", script_internal_call(internal_m2n_camera_get_background));
    reg.add_internal_call("internal_m2n_camera_set_background", script_internal_call(internal_m2n_camera_set_background));
    reg.add_internal_call("internal_m2n_camera_get_background_color",
                          script_internal_call(internal_m2n_camera_get_background_color));
    reg.add_internal_call("internal_m2n_camera_set_background_color",
                          script_internal_call(internal_m2n_camera_set_background_color));
    reg.add_internal_call("internal_m2n_camera_get_render_every",
                          script_internal_call(internal_m2n_camera_get_render_every));
    reg.add_internal_call("internal_m2n_camera_set_render_every",
                          script_internal_call(internal_m2n_camera_set_render_every));
    reg.add_internal_call("internal_m2n_camera_render", script_internal_call(internal_m2n_camera_render));
    reg.add_internal_call("internal_m2n_camera_get_main", script_internal_call(internal_m2n_camera_get_main));

    auto render_texture_reg = dotnet::internal_call_registry("Unravel.Core.RenderTexture");
    render_texture_reg.add_internal_call("internal_m2n_render_texture_create",
                                         script_internal_call(internal_m2n_render_texture_create));
    render_texture_reg.add_internal_call("internal_m2n_render_texture_release",
                                         script_internal_call(internal_m2n_render_texture_release));
    render_texture_reg.add_internal_call("internal_m2n_render_texture_get_size",
                                         script_internal_call(internal_m2n_render_texture_get_size));
    reg.add_internal_call("internal_m2n_camera_world_to_screen_point",
                          script_internal_call(internal_m2n_camera_world_to_screen_point));
    reg.add_internal_call("internal_m2n_camera_world_to_viewport_point",
                          script_internal_call(internal_m2n_camera_world_to_viewport_point));
    reg.add_internal_call("internal_m2n_camera_viewport_to_world_point",
                          script_internal_call(internal_m2n_camera_viewport_to_world_point));
}

} // namespace unravel
