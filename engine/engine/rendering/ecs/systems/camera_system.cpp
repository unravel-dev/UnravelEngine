#include "camera_system.h"

#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/profiler/profiler.h>
#include <logging/logging.h>

#include <hpp/optional.hpp>

#include <algorithm>

namespace unravel
{
namespace
{
/// Where an entity stands in the Hierarchy: its index among its siblings at each level, from its root down.
auto get_hierarchy_place(entt::handle entity) -> std::vector<std::size_t>
{
    std::vector<std::size_t> place;
    for(entt::handle current = entity; current;)
    {
        const auto* transform = current.try_get<transform_component>();
        if(transform == nullptr)
        {
            break;
        }
        place.push_back(transform->get_sibling_index());
        current = transform->get_parent();
    }
    std::reverse(place.begin(), place.end());
    return place;
}

/// Whether @p camera_comp is one of the cameras of @p kind.
auto is_of_kind(const camera_component& camera_comp, camera_kind kind) -> bool
{
    return camera_comp.has_target() == (kind == camera_kind::target);
}

/// Whether a camera at @p lhs_place in the Hierarchy runs before one at @p rhs_place, both of one Order. Roots of
/// additive scenes can share a place: the entity decides then, so every caller orders them alike.
auto runs_before_in_hierarchy(const std::vector<std::size_t>& lhs_place,
                              entt::entity lhs,
                              const std::vector<std::size_t>& rhs_place,
                              entt::entity rhs) -> bool
{
    if(lhs_place != rhs_place)
    {
        return lhs_place < rhs_place;
    }
    return entt::to_integral(lhs) < entt::to_integral(rhs);
}

/// A camera as collect_ordered_cameras sorts it. Its place in the Hierarchy is looked up only when its Order ties
/// with another's, since the lookup walks up to its root.
struct ordered_camera
{
    entt::handle entity;
    int order{};
    mutable hpp::optional<std::vector<std::size_t>> place;

    auto get_place() const -> const std::vector<std::size_t>&
    {
        if(!place)
        {
            place = get_hierarchy_place(entity);
        }
        return *place;
    }
};

/// Whether @p point lies in @p rect: its left and top edges are in it, its right and bottom edges are the next rect's.
auto is_in_rect(const urect32_t& rect, const math::vec2& point) -> bool
{
    return point.x >= float(rect.left) && point.x < float(rect.right) && point.y >= float(rect.top) &&
           point.y < float(rect.bottom);
}

/// Whether @p camera shows the cameras under it where its scene is empty (a Transparent background).
auto is_see_through(entt::handle camera) -> bool
{
    return camera.get<camera_component>().get_background() == camera_background::transparent;
}

/// Moves the cameras of @p layout whose rects lie inside @p rect to its hidden ones: @p camera, drawn after them over
/// @p rect, leaves the screen none of their pixels.
void hide_covered_cameras(screen_layout& layout, entt::handle camera, const urect32_t& rect)
{
    if(layout.base.entity && rect.contains(layout.base.rect))
    {
        layout.hidden.push_back({layout.base.entity, camera});
        layout.base = {};
    }
    const auto covered = std::stable_partition(layout.overlays.begin(),
                                               layout.overlays.end(),
                                               [&](const placed_camera& under)
                                               {
                                                   return !rect.contains(under.rect);
                                               });
    for(auto it = covered; it != layout.overlays.end(); ++it)
    {
        layout.hidden.push_back({it->entity, camera});
    }
    layout.overlays.erase(covered, layout.overlays.end());
}
} // namespace

auto placed_camera::to_camera_point(const math::vec2& screen_point) const -> math::vec2
{
    return screen_point - math::vec2(float(rect.left), float(rect.top));
}

auto screen_layout::empty() const -> bool
{
    return !base.entity && overlays.empty();
}

auto screen_layout::find_at(const math::vec2& point) const -> placed_camera
{
    // The last camera drawn is on top; the highest see-through one answers where nothing is under it.
    placed_camera see_through;
    for(auto it = overlays.rbegin(); it != overlays.rend(); ++it)
    {
        if(!is_in_rect(it->rect, point))
        {
            continue;
        }
        if(!it->see_through)
        {
            return *it;
        }
        if(!see_through.entity)
        {
            see_through = *it;
        }
    }
    if(base.entity && is_in_rect(base.rect, point))
    {
        return base;
    }
    return see_through;
}

auto screen_layout::find_all_at(const math::vec2& point) const -> std::vector<placed_camera>
{
    std::vector<placed_camera> cameras;
    for(auto it = overlays.rbegin(); it != overlays.rend(); ++it)
    {
        if(!is_in_rect(it->rect, point))
        {
            continue;
        }
        cameras.push_back(*it);
        if(!it->see_through)
        {
            return cameras;
        }
    }
    if(base.entity && is_in_rect(base.rect, point))
    {
        cameras.push_back(base);
    }
    return cameras;
}

auto screen_layout::world_to_screen(const math::vec3& world, math::vec2& screen_point) const -> bool
{
    // The point a camera sees it at counts only where no camera drawn after it covers that point.
    const auto shows = [&](const placed_camera& placed) -> bool
    {
        const auto& cam = placed.entity.get<camera_component>().get_camera();
        if(cam.world_to_view_depth(world) <= 0.0f)
        {
            return false;
        }
        const auto local = cam.world_to_viewport(world);
        const math::vec2 point(local.x + float(placed.rect.left), local.y + float(placed.rect.top));
        const auto shown = find_all_at(point);
        const bool is_shown = std::any_of(shown.begin(),
                                          shown.end(),
                                          [&](const placed_camera& camera)
                                          {
                                              return camera.entity == placed.entity;
                                          });
        if(!is_shown)
        {
            return false;
        }
        screen_point = point;
        return true;
    };
    for(auto it = overlays.rbegin(); it != overlays.rend(); ++it)
    {
        if(shows(*it))
        {
            return true;
        }
    }
    return base.entity && shows(base);
}

auto screen_layout::is_over_another(const placed_camera& placed) const -> bool
{
    const auto overlay = std::find_if(overlays.begin(),
                                      overlays.end(),
                                      [&](const placed_camera& candidate)
                                      {
                                          return candidate.entity == placed.entity;
                                      });
    if(overlay == overlays.end())
    {
        return false;
    }
    // The base fills the screen under every overlay.
    if(base.entity)
    {
        return true;
    }
    return std::any_of(overlays.begin(),
                       overlay,
                       [&](const placed_camera& under)
                       {
                           return under.rect.overlaps(overlay->rect);
                       });
}

auto screen_layout::find_hider(entt::handle camera) const -> entt::handle
{
    const auto it = std::find_if(hidden.begin(),
                                 hidden.end(),
                                 [&](const hidden_camera& hidden_one)
                                 {
                                     return hidden_one.entity == camera;
                                 });
    return it == hidden.end() ? entt::handle{} : it->hidden_by;
}

auto make_screen_layout(scene& scn, const usize32_t& screen_size) -> screen_layout
{
    const urect32_t screen(0, 0, screen_size.width, screen_size.height);
    screen_layout layout;
    for(const auto camera : collect_ordered_cameras(scn, camera_kind::screen))
    {
        const auto rect = camera.get<camera_component>().get_screen_rect(screen_size);
        if(rect.width() == 0 || rect.height() == 0)
        {
            continue;
        }
        const bool see_through = is_see_through(camera);
        if(!see_through)
        {
            hide_covered_cameras(layout, camera, rect);
            if(rect == screen)
            {
                layout.base = {camera, rect};
                continue;
            }
        }
        layout.overlays.push_back({camera, rect, see_through});
    }
    return layout;
}

auto collect_ordered_cameras(scene& scn, camera_kind kind) -> std::vector<entt::handle>
{
    std::vector<ordered_camera> cameras;
    scn.registry->view<camera_component, active_component>().each(
        [&](auto e, auto&& camera_comp, auto&& /*active*/)
        {
            if(!is_of_kind(camera_comp, kind))
            {
                return;
            }
            cameras.push_back({scn.create_handle(e), camera_comp.get_order()});
        });
    std::sort(cameras.begin(),
              cameras.end(),
              [](const ordered_camera& lhs, const ordered_camera& rhs)
              {
                  if(lhs.order != rhs.order)
                  {
                      return lhs.order < rhs.order;
                  }
                  return runs_before_in_hierarchy(lhs.get_place(), lhs.entity.entity(), rhs.get_place(), rhs.entity.entity());
              });
    std::vector<entt::handle> ordered;
    ordered.reserve(cameras.size());
    for(const auto& camera : cameras)
    {
        ordered.push_back(camera.entity);
    }
    return ordered;
}

auto find_main_camera(scene& scn) -> entt::handle
{
    const auto cameras = collect_ordered_cameras(scn, camera_kind::screen);
    return cameras.empty() ? entt::handle{} : cameras.front();
}

auto camera_system::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    return true;
}

auto camera_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    return true;
}

void camera_system::on_frame_update(scene& scn, const frame_times& times)
{

}


void camera_system::on_frame_before_render(scene& scn, const frame_times& times)
{
    APP_SCOPE_PERF("Camera/System Before Render");
    scn.registry->view<transform_component, camera_component>().each(
        [&](auto e, auto&& transform, auto&& camera)
        {
            if(!scn.registry->all_of<active_component>(e))
            {
                camera.release_resources();
            }
            camera.update(transform.get_transform_global());
        });
}


void camera_system::on_play_begin(hpp::span<const entt::handle> entities, delta_t dt)
{
    for(auto e : entities)
    {
        if(auto camera_comp = e.try_get<camera_component>())
        {
            auto& transform_comp = e.get<transform_component>();
            camera_comp->update(transform_comp.get_transform_global());
        }
    }
}


} // namespace unravel
