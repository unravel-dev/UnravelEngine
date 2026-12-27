#include "gizmo_entity.h"
#include "gizmos.h"
#include "../gizmos_renderer.h"
#include "glm/ext.hpp"
#include "imgui/imgui_internal.h"

#include <editor/hub/panels/viewport_image.h>
#include <engine/meta/ecs/components/all_components.h>

#include <engine/assets/asset_manager.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/navigation/ecs/components/nav_build_around_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_obstacles.h>
#include <engine/navigation/nav_volume_build.h>
#include <editor/navigation/nav_agent_overlay.h>
#include <editor/navigation/nav_overlay.h>
#include <engine/settings/settings.h>

#include <editor/editing/thumbnail_manager.h>
#include <editor/editing/editing_manager.h>
#include <editor/imgui/imgui_interface.h>
#include <hpp/type_name.hpp>
#include <hpp/utility.hpp>

#include <array>

namespace unravel
{
namespace
{
auto vec3_to_bx(const math::vec3& data) -> bx::Vec3
{
    return {data.x, data.y, data.z};
}

auto vec3_from_bx(const bx::Vec3& data) -> math::vec3
{
    return {data.x, data.y, data.z};
}

/// Colour of a point or spot light's emitter outline (ABGR), apart from the green range gizmos.
constexpr uint32_t LIGHT_SOURCE_SHAPE_COLOR = 0xff40c0ff;
/// Coarse tessellation, as the spot cone gizmos use: the outline only has to read as a shape.
constexpr uint8_t LIGHT_SOURCE_SHAPE_LOD = 3;

/// Outlines a point or spot light's emitter (light::source_radius / source_length): a sphere, a
/// tube along the light's local Y axis, or a capsule. Nothing for a point source.
void draw_light_source_shape(gfx::dd_raii& dd, const light& light_data, const math::transform& world)
{
    if(light_data.type == light_type::directional ||
       (light_data.source_radius <= 0.0f && light_data.source_length <= 0.0f))
    {
        return;
    }
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setColor(LIGHT_SOURCE_SHAPE_COLOR);
    dd.encoder.setWireframe(true);
    dd.encoder.setLod(LIGHT_SOURCE_SHAPE_LOD);
    const math::vec3 center = world.get_position();
    const math::vec3 half_axis = 0.5f * light_data.compute_source_axis(world.y_unit_axis());
    if(light_data.source_length <= 0.0f)
    {
        dd.encoder.draw(bx::Sphere{vec3_to_bx(center), light_data.source_radius});
        return;
    }
    if(light_data.source_radius > 0.0f)
    {
        dd.encoder.drawCapsule(vec3_to_bx(center - half_axis), vec3_to_bx(center + half_axis), light_data.source_radius);
        return;
    }
    dd.encoder.moveTo(vec3_to_bx(center - half_axis));
    dd.encoder.lineTo(vec3_to_bx(center + half_axis));
}

/// The marker of the point a reflection probe captures from.
constexpr float PROBE_CAPTURE_POINT_SIZE = 0.1f;

/// Marks the point @p probe captures from, with a line to it from the probe's centre. Nothing while it is the centre.
void draw_probe_capture_point(gfx::dd_raii& dd, const reflection_probe& probe, const math::transform& world)
{
    const math::vec3 offset = probe.get_world_capture_offset(world);
    if(offset == math::vec3(0.0f))
    {
        return;
    }
    const math::vec3 center = world.get_position();
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setColor(0xff00ff00);
    dd.encoder.setWireframe(true);
    dd.encoder.setLod(LIGHT_SOURCE_SHAPE_LOD);
    dd.encoder.moveTo(vec3_to_bx(center));
    dd.encoder.lineTo(vec3_to_bx(center + offset));
    dd.encoder.draw(bx::Sphere{vec3_to_bx(center + offset), PROBE_CAPTURE_POINT_SIZE});
}

/// Colour of a particle emitter's forces (ABGR), apart from its bounds, shape and direction gizmos.
constexpr uint32_t EMITTER_FORCE_COLOR = 0xffff60e0;
/// The ring the axis forces are drawn on, in the simulation's units, the arrows on it, and the marker of the point the
/// particles converge on.
constexpr float EMITTER_FORCE_RING_RADIUS = 1.0f;
constexpr float EMITTER_FORCE_ARROW_LENGTH = 0.3f;
constexpr float EMITTER_FORCE_TARGET_SIZE = 0.15f;
constexpr int EMITTER_FORCE_ARROWS = 4;

/// An arrow from @p from along the unit vector @p direction, its head spread along @p side.
void draw_emitter_force_arrow(gfx::dd_raii& dd, const math::vec3& from, const math::vec3& direction, const math::vec3& side)
{
    const math::vec3 tip = from + direction * EMITTER_FORCE_ARROW_LENGTH;
    const math::vec3 back = tip - direction * (EMITTER_FORCE_ARROW_LENGTH * 0.4f);
    const math::vec3 spread = side * (EMITTER_FORCE_ARROW_LENGTH * 0.2f);
    dd.encoder.moveTo(vec3_to_bx(from));
    dd.encoder.lineTo(vec3_to_bx(tip));
    dd.encoder.lineTo(vec3_to_bx(back + spread));
    dd.encoder.moveTo(vec3_to_bx(tip));
    dd.encoder.lineTo(vec3_to_bx(back - spread));
}

/// The axis Orbit and Radial act about: a line through @p origin along the unit vector @p axis, and a ring about it
/// whose arrows show the way round (@p orbit_speed) and the way out or in (@p radial_speed).
void draw_emitter_force_axis(gfx::dd_raii& dd, const math::vec3& origin, const math::vec3& axis, float orbit_speed, float radial_speed)
{
    const math::vec3 reference = math::abs(axis.y) < 0.99f ? math::vec3(0.0f, 1.0f, 0.0f) : math::vec3(1.0f, 0.0f, 0.0f);
    const math::vec3 first = math::normalize(math::cross(reference, axis));
    const math::vec3 second = math::cross(axis, first);
    dd.encoder.moveTo(vec3_to_bx(origin - axis * EMITTER_FORCE_RING_RADIUS));
    dd.encoder.lineTo(vec3_to_bx(origin + axis * EMITTER_FORCE_RING_RADIUS));
    draw_emitter_force_arrow(dd, origin + axis * EMITTER_FORCE_RING_RADIUS, axis, first);
    dd.encoder.drawCircle(vec3_to_bx(axis), vec3_to_bx(origin), EMITTER_FORCE_RING_RADIUS);
    for(int i = 0; i < EMITTER_FORCE_ARROWS; ++i)
    {
        const float turn = math::two_pi<float>() * float(i) / float(EMITTER_FORCE_ARROWS);
        const math::vec3 outward = first * math::cos(turn) + second * math::sin(turn);
        // The way a positive orbit speed carries a particle that is outward of the axis.
        const math::vec3 around = math::cross(axis, outward);
        const math::vec3 on_ring = origin + outward * EMITTER_FORCE_RING_RADIUS;
        if(orbit_speed != 0.0f)
        {
            draw_emitter_force_arrow(dd, on_ring, orbit_speed > 0.0f ? around : -around, outward);
        }
        if(radial_speed != 0.0f)
        {
            draw_emitter_force_arrow(dd, on_ring, radial_speed > 0.0f ? outward : -outward, around);
        }
    }
}

/// A particle emitter's forces: the axis Orbit and Radial act about, and the point its particles converge on with a
/// line to it from the emitter.
void draw_emitter_forces(gfx::dd_raii& dd, const particle_emitter_component& emitter, const math::transform& world)
{
    const bool has_axis_force = emitter.get_orbit_speed() != 0.0f || emitter.get_radial_speed() != 0.0f;
    if(!has_axis_force && !emitter.get_converge_to_point())
    {
        return;
    }
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setColor(EMITTER_FORCE_COLOR);
    dd.encoder.setWireframe(true);
    if(has_axis_force && emitter.get_simulation_space() == ps_soa::simulation_space::local)
    {
        // Local particles turn about the axis in the emitter's space, scale and all.
        dd.encoder.pushTransform((const float*)world);
        draw_emitter_force_axis(dd, math::vec3(0.0f), emitter.get_force_direction(), emitter.get_orbit_speed(), emitter.get_radial_speed());
        dd.encoder.popTransform();
    }
    else if(has_axis_force)
    {
        const math::vec3 turned = world.transform_vector(emitter.get_force_direction());
        const float length = math::length(turned);
        const math::vec3 axis = length > math::epsilon<float>() ? turned / length : emitter.get_force_direction();
        draw_emitter_force_axis(dd, math::vec3(world.get_position()), axis, emitter.get_orbit_speed(), emitter.get_radial_speed());
    }
    if(emitter.get_converge_to_point())
    {
        const math::vec3 origin(world.get_position());
        const math::vec3 target = emitter.get_converge_point(world);
        dd.encoder.moveTo(vec3_to_bx(origin));
        dd.encoder.lineTo(vec3_to_bx(target));
        dd.encoder.drawCircle(Axis::X, target.x, target.y, target.z, EMITTER_FORCE_TARGET_SIZE);
        dd.encoder.drawCircle(Axis::Y, target.x, target.y, target.z, EMITTER_FORCE_TARGET_SIZE);
        dd.encoder.drawCircle(Axis::Z, target.x, target.y, target.z, EMITTER_FORCE_TARGET_SIZE);
    }
}

/// The colour of area @p area as the project gives it, with alpha @p alpha, as debug draw takes it.
auto get_nav_area_abgr(rtti::context& ctx, uint8_t area, uint8_t alpha) -> uint32_t
{
    return nav_overlay::to_abgr(get_nav_area_color(get_project_nav_areas(ctx), area), float(alpha) / 255.0f);
}

/// A Nav Mesh Volume's box and, on its floor, the borders of the tiles it covers.
void draw_nav_volume(rtti::context& ctx, entt::handle e, gfx::dd_raii& dd)
{
    const float tile_size = get_nav_project_tile_size(ctx);
    const auto info = get_nav_volume_info(e);
    const math::bbox& bounds = info.bounds;
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setWireframe(true);
    dd.encoder.setColor(0xff7fe05a);
    bx::Aabb box;
    box.min = vec3_to_bx(bounds.min);
    box.max = vec3_to_bx(bounds.max);
    dd.encoder.draw(box);
    const auto tiles = get_nav_volume_tiles(info, tile_size);
    if(tiles.empty() || tiles.size() > 64 * 64)
    {
        return;
    }
    int32_t x0 = tiles.front().x;
    int32_t z0 = tiles.front().z;
    int32_t x1 = x0;
    int32_t z1 = z0;
    for(const auto& coord : tiles)
    {
        x0 = std::min(x0, coord.x);
        z0 = std::min(z0, coord.z);
        x1 = std::max(x1, coord.x);
        z1 = std::max(z1, coord.z);
    }
    const float y = bounds.min.y;
    dd.encoder.setColor(0x997fe05a);
    for(int32_t x = x0; x <= x1 + 1; ++x)
    {
        dd.encoder.moveTo(float(x) * tile_size, y, float(z0) * tile_size);
        dd.encoder.lineTo(float(x) * tile_size, y, float(z1 + 1) * tile_size);
    }
    for(int32_t z = z0; z <= z1 + 1; ++z)
    {
        dd.encoder.moveTo(float(x0) * tile_size, y, float(z) * tile_size);
        dd.encoder.lineTo(float(x1 + 1) * tile_size, y, float(z) * tile_size);
    }
}

/// @p mark as wire lines in the colour set: an upright cylinder, or its footprint between its two heights.
void draw_nav_mark(const nav_area_mark& mark, gfx::dd_raii& dd)
{
    if(mark.shape == nav_area_mark::shape_kind::cylinder)
    {
        const math::vec3 top = mark.base + math::vec3(0.0f, mark.height, 0.0f);
        dd.encoder.drawCylinder(vec3_to_bx(mark.base), vec3_to_bx(top), mark.radius);
        return;
    }
    const auto& footprint = mark.footprint;
    for(size_t i = 0; i < footprint.size(); ++i)
    {
        const auto& from = footprint[i];
        const auto& to = footprint[(i + 1) % footprint.size()];
        for(const float y : {mark.min_y, mark.max_y})
        {
            dd.encoder.moveTo(from.x, y, from.y);
            dd.encoder.lineTo(to.x, y, to.y);
        }
        dd.encoder.moveTo(from.x, mark.min_y, from.y);
        dd.encoder.lineTo(from.x, mark.max_y, from.y);
    }
}

/// A Nav Area's box or cylinder in its area's colour: the ground it marks in Mark Volume mode.
void draw_nav_area(rtti::context& ctx, entt::handle e, gfx::dd_raii& dd)
{
    const auto& component = e.get<nav_area_component>();
    const auto area = get_nav_area_volume(e);
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setWireframe(true);
    dd.encoder.setColor(get_nav_area_abgr(ctx, component.area.index, 0xff));
    draw_nav_mark(area.mark, dd);
}

/// A Nav Obstacle's shapes: in the Not Walkable colour while cut out of the mesh, orange while agents steer round it.
void draw_nav_obstacle(rtti::context& ctx, entt::handle e, gfx::dd_raii& dd)
{
    const auto marks = get_nav_obstacle_marks(e);
    const bool is_carved = ctx.has<nav_system>() && ctx.get_cached<nav_system>().get_runtime().is_obstacle_carved(marks.id);
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setWireframe(true);
    dd.encoder.setColor(is_carved ? get_nav_area_abgr(ctx, uint8_t(nav_area::not_walkable), 0xff) : 0xff0080ff);
    for(const auto& mark : marks.marks)
    {
        draw_nav_mark(mark, dd);
    }
}

/// A Nav Build Around's two circles round its entity: the tiles within the inner one are built, those past the outer
/// one dropped.
void draw_nav_build_around(entt::handle e, gfx::dd_raii& dd)
{
    const auto& around = e.get<nav_build_around_component>();
    const math::vec3 position(e.get<transform_component>().get_position_global());
    const float build = std::max(around.build_radius, 0.0f);
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setWireframe(true);
    dd.encoder.setColor(0xff40c0ff);
    dd.encoder.drawCircle(Axis::Y, position.x, position.y, position.z, build);
    dd.encoder.setColor(0xff306080);
    dd.encoder.drawCircle(Axis::Y, position.x, position.y, position.z, std::max(around.drop_radius, build));
}

/// The point at @p t along a link's way from @p from to @p to, the way the crowd moves an agent on it: an arc for a
/// jump, off the edge then a fall for a drop, a straight line for the rest.
auto get_nav_link_way_point(const math::vec3& from, const math::vec3& to, nav_link_traversal traversal, float t) -> math::vec3
{
    const math::vec3 straight = math::mix(from, to, t);
    if(traversal == nav_link_traversal::jump)
    {
        const float apex = std::max(0.4f, math::length(math::vec2(to.x - from.x, to.z - from.z)) * 0.25f);
        return straight + math::vec3(0.0f, 4.0f * apex * t * (1.0f - t), 0.0f);
    }
    if(traversal == nav_link_traversal::drop)
    {
        const math::vec3 across = math::mix(from, to, std::min(t * 2.0f, 1.0f));
        return math::vec3(across.x, from.y + (to.y - from.y) * t * t, across.z);
    }
    return straight;
}

/// A Nav Link: its way from start to end in the shape of its traversal, a bar of its width at each end, and an arrow
/// at each end it can be crossed toward. Grey while it is turned off.
void draw_nav_link(rtti::context& ctx, entt::handle e, gfx::dd_raii& dd)
{
    const auto& link = e.get<nav_link_component>();
    const auto& world = e.get<transform_component>().get_transform_global();
    const math::vec3 start(world.transform_coord(math::transform::position_t(link.start)));
    const math::vec3 end(world.transform_coord(math::transform::position_t(link.end)));
    math::vec3 way = end - start;
    way.y = 0.0f;
    const float across = math::length(way);
    const math::vec3 forward = across > 1e-4f ? way / across : math::vec3(0.0f, 0.0f, 1.0f);
    const math::vec3 side(-forward.z, 0.0f, forward.x);
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setWireframe(true);
    dd.encoder.setColor(link.enabled ? get_nav_area_abgr(ctx, link.area.index, 0xff) : 0xff808080);
    constexpr int segments = 16;
    dd.encoder.moveTo(vec3_to_bx(start));
    for(int i = 1; i <= segments; ++i)
    {
        dd.encoder.lineTo(vec3_to_bx(get_nav_link_way_point(start, end, link.traversal, float(i) / float(segments))));
    }
    const float half_width = link.width * 0.5f;
    for(const auto& point : {start, end})
    {
        dd.encoder.drawCircle(Axis::Y, point.x, point.y, point.z, 0.15f);
        if(half_width > 0.0f)
        {
            dd.encoder.moveTo(vec3_to_bx(point - side * half_width));
            dd.encoder.lineTo(vec3_to_bx(point + side * half_width));
        }
    }
    const auto draw_arrow = [&](const math::vec3& tip, const math::vec3& toward)
    {
        dd.encoder.moveTo(vec3_to_bx(tip - toward * 0.3f + side * 0.15f + math::vec3(0.0f, 0.05f, 0.0f)));
        dd.encoder.lineTo(vec3_to_bx(tip + math::vec3(0.0f, 0.05f, 0.0f)));
        dd.encoder.lineTo(vec3_to_bx(tip - toward * 0.3f - side * 0.15f + math::vec3(0.0f, 0.05f, 0.0f)));
    };
    draw_arrow(end, forward);
    if(link.two_way)
    {
        draw_arrow(start, -forward);
    }
}

/// The world bounds of a model, and of its submeshes when asked for, colored by LOD. An early return leaves only
/// this part, so that the gizmos of the entity's other components still draw.
void draw_model_bounds(model_component& model_comp,
                       const gizmos_data& settings,
                       const camera& cam,
                       gfx::dd_raii& dd,
                       dd_2d_raii& dd_2d)
{
    const auto& frustum = cam.get_frustum();
    // The model drawn (a broken destructible's pieces in place of the model): its LODs, bounds and render proxies are
    // what the render path keeps.
    const auto& model = model_comp.get_drawn_model();
    if(!model.is_valid())
    {
        return;
    }

    // world bounds

    auto& current_lod_data = model_comp.get_lod_data_for_camera(&cam, gfx::get_render_frame());

    current_lod_data.calculate_screen_rect(cam);


    //lods - gate on the pose-aware world AABB so the overlay tracks animated geometry.
    if(frustum.test_aabb(model_comp.get_world_bounds()))
    {   
        static constexpr std::array<uint32_t, 5> lod_colors_abgr = {
            0xff00ff00, // LOD 0: green
            0xff00ffff, // LOD 1: yellow
            0xff0080ff, // LOD 2: orange
            0xff0000ff, // LOD 3: red
            0xffff00ff, // LOD 4+: magenta
        };
        static constexpr std::array<ImU32, 5> lod_colors_im = {
            IM_COL32(0, 255, 0, 255),
            IM_COL32(255, 255, 0, 255),
            IM_COL32(255, 128, 0, 255),
            IM_COL32(255, 0, 0, 255),
            IM_COL32(255, 0, 255, 255),
        };

        const auto color_index = std::min<size_t>(current_lod_data.current_lod_index, lod_colors_abgr.size() - 1);

        auto world_bounds = model_comp.get_world_bounds();

        {
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.setColor(lod_colors_abgr[color_index]);
            dd.encoder.setWireframe(true);
            bx::Aabb aabb;
            aabb.min = vec3_to_bx(world_bounds.min);
            aabb.max = vec3_to_bx(world_bounds.max);
            dd.encoder.draw(aabb);
        }

        // dd_2d.callbacks.push_back([color_index, rect = current_lod_data.rect]()
        // {
        //     const auto label_color = lod_colors_im[color_index];

        //     auto window = ImGui::GetCurrentWindow();
        //     auto draw_list = window->DrawList;
        //     if(rect.width() > 0 && rect.height() > 0)
        //     {
        
        //         draw_list->AddRect(ImVec2(rect.left, rect.top), ImVec2(rect.right, rect.bottom), label_color);
        //         auto draw_aligned_text = [&](ImVec2 pos, float align,const std::string& text)
        //         {
        //             auto text_size = ImGui::CalcTextSize(text.c_str());
        //             pos.x += (rect.width() - text_size.x) * align;
        //             draw_list->AddText(pos, label_color, text.c_str());
        //         };
        //         draw_aligned_text(ImVec2(rect.left, rect.bottom), 0.5f, fmt::format("LOD: {}", current_lod_data.current_lod_index));
        //     }
        // });

        // Per-submesh LOD: driven by the same cached world-space AABBs (per-instance and
        // skinned) and the same selection logic as the render path, so the displayed LOD
        // is exactly what gets submitted. Boxes/labels are color-coded by LOD.
        if(settings.show_model_submesh_bounds)
        {
           
            const auto& proxies = model_comp.get_render_proxies();
            const uint32_t base_lod = current_lod_data.current_lod_index;

            const auto lod = model.get_lod(base_lod);
            if(!lod)
            {
                return;
            }
            const auto& mesh = lod.get();

            auto draw_submesh_lod = [&](uint32_t submesh_index, const math::bbox& bounds) -> void
            {
                if(!bounds.is_populated() || !frustum.test_aabb(bounds))
                {
                    return;
                }

                const uint32_t effective_lod =
                    model.calculate_submesh_lod_from_world_bounds(*mesh, submesh_index, base_lod, bounds, cam);
                const auto color_index = std::min<size_t>(effective_lod, lod_colors_abgr.size() - 1);

                DebugDrawEncoderScopePush scope(dd.encoder);
                dd.encoder.setColor(lod_colors_abgr[color_index]);
                dd.encoder.setWireframe(true);
                bx::Aabb aabb;
                aabb.min = vec3_to_bx(bounds.min);
                aabb.max = vec3_to_bx(bounds.max);
                dd.encoder.draw(aabb);

                const auto center = bounds.get_center();
                const auto label_color = lod_colors_im[color_index];
                dd_2d.callbacks.push_back(
                    [center, effective_lod, label_color](const camera& view_camera, const viewport_image& image) -> void
                    {
                        const auto on_window = image.world_to_window(view_camera, center);
                        if(!on_window)
                        {
                            return;
                        }
                        auto window = ImGui::GetCurrentWindow();
                        auto draw_list = window->DrawList;
                        const auto text = fmt::format("LOD: {}", effective_lod);
                        const auto text_size = ImGui::CalcTextSize(text.c_str());
                        const ImVec2 pos(on_window->x - text_size.x * 0.5f, on_window->y - text_size.y * 0.5f);
                        draw_list->AddText(pos, label_color, text.c_str());
                    });
            };

            // Both sources can coexist on one model (rigid node-attached submeshes use
            // instance bounds, skinned submeshes use skinned bounds); unpopulated records
            // are skipped inside draw_submesh_lod.
            for(size_t submesh_index = 0; submesh_index < proxies.instance_bounds.size(); ++submesh_index)
            {
                for(const auto& bounds : proxies.instance_bounds[submesh_index])
                {
                    draw_submesh_lod(static_cast<uint32_t>(submesh_index), bounds);
                }
            }
            for(size_t submesh_index = 0; submesh_index < proxies.skinned_bounds.size(); ++submesh_index)
            {
                draw_submesh_lod(static_cast<uint32_t>(submesh_index), proxies.skinned_bounds[submesh_index]);
            }
        }
    }
}

} // namespace

void gizmo_entity::draw(rtti::context& ctx, entt::meta_any& var, const camera& cam, gfx::dd_raii& dd1, dd_2d_raii& dd_2d)
{
    auto e = var.cast<entt::handle>();

    if(!e || !e.all_of<transform_component>())
        return;

    auto& em = ctx.get_cached<editing_manager>();
    auto& transform_comp = e.get<transform_component>();
    const auto& world_transform = transform_comp.get_transform_global();

    gfx::dd_raii dd(dd1.view);
    if(e.all_of<camera_component>() && em.gizmos.show_camera)
    {
        auto& selected_camera_comp = e.get<camera_component>();
        auto& selected_camera = selected_camera_comp.get_camera();
        const auto view_proj = selected_camera.get_view_projection();
        const auto bounds = selected_camera.get_local_bounding_box();
        DebugDrawEncoderScopePush scope(dd.encoder);
        dd.encoder.setColor(0xffffffff);
        dd.encoder.setWireframe(true);
        if(selected_camera.get_projection_mode() == projection_mode::perspective)
        {
            dd.encoder.drawFrustum(&view_proj);
            
        }
        else
        {
            bx::Aabb aabb;
            aabb.min = vec3_to_bx(bounds.min);
            aabb.max = vec3_to_bx(bounds.max);
            dd.encoder.pushTransform((const float*)world_transform);
            dd.encoder.draw(aabb);
            dd.encoder.popTransform();
            
        }
    }

    if(e.all_of<light_component>() && em.gizmos.show_light)
    {
        const auto& light_comp = e.get<light_component>();
        const auto& light = light_comp.get_light();
        // Where the renderer places the light: the gizmo points where the light shines.
        const auto light_frame = light_component::get_light_frame(world_transform);

        if(light.type == light_type::spot)
        {
            auto adjacent = light.spot_data.get_range();
            {
                auto tan_angle = math::tan(math::radians(light.spot_data.get_outer_angle() * 0.5f));
                // oposite = tan * adjacent
                auto oposite = tan_angle * adjacent;
                DebugDrawEncoderScopePush scope(dd.encoder);
                dd.encoder.setColor(0xff00ff00);
                dd.encoder.setWireframe(true);
                dd.encoder.setLod(3);
                math::vec3 from = light_frame.get_position();
                math::vec3 to = from + light_frame.z_unit_axis() * adjacent;
                dd.encoder.drawCone(vec3_to_bx(to), vec3_to_bx(from), oposite);
            }
            {
                auto tan_angle = math::tan(math::radians(light.spot_data.get_inner_angle() * 0.5f));
                // oposite = tan * adjacent
                auto oposite = tan_angle * adjacent;
                DebugDrawEncoderScopePush scope(dd.encoder);
                dd.encoder.setColor(0xff00ffff);
                dd.encoder.setWireframe(true);
                dd.encoder.setLod(3);
                math::vec3 from = light_frame.get_position();
                math::vec3 to = from + light_frame.z_unit_axis() * adjacent;
                dd.encoder.drawCone(vec3_to_bx(to), vec3_to_bx(from), oposite);
            }
        }
        else if(light.type == light_type::point)
        {
            auto radius = light.point_data.range;
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.setColor(0xff00ff00);
            dd.encoder.setWireframe(true);
            math::vec3 center = light_frame.get_position();
            dd.encoder.drawCircle(Axis::X, center.x, center.y, center.z, radius);
            dd.encoder.drawCircle(Axis::Y, center.x, center.y, center.z, radius);
            dd.encoder.drawCircle(Axis::Z, center.x, center.y, center.z, radius);
        }
        else if(light.type == light_type::directional)
        {
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.setLod(255);
            dd.encoder.setColor(0xff00ff00);
            dd.encoder.setWireframe(true);
            math::vec3 from1 = light_frame.get_position();
            math::vec3 to1 = from1 + light_frame.z_unit_axis() * 1.0f;

            bx::Cylinder cylinder = {vec3_to_bx(from1), vec3_to_bx(to1), 0.1f};

            dd.encoder.draw(cylinder);
            math::vec3 from2 = to1;
            math::vec3 to2 = from2 + light_frame.z_unit_axis() * 0.5f;

            bx::Cone cone = {vec3_to_bx(from2), vec3_to_bx(to2), 0.25f};
            dd.encoder.draw(cone);
        }
        draw_light_source_shape(dd, light, light_frame);
    }

    if(e.all_of<reflection_probe_component>() && em.gizmos.show_reflection_probe)
    {
        const auto& probe_comp = e.get<reflection_probe_component>();
        const auto& probe = probe_comp.get_probe();
        if(probe.type == probe_type::box)
        {
     
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.setColor(0xff00ff00);
            dd.encoder.setWireframe(true);
            dd.encoder.pushTransform((const float*)world_transform);
            bx::Aabb aabb;
            aabb.min = vec3_to_bx(-probe.box_data.extents);
            aabb.max = vec3_to_bx(probe.box_data.extents);
            dd.encoder.draw(aabb);
            dd.encoder.popTransform();
            
        }
        else
        {
          
            auto radius = probe.get_sphere_radius(world_transform.get_scale());
            auto transform = world_transform;
            transform.reset_scale();
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.setColor(0xff00ff00);
            dd.encoder.setWireframe(true);
            dd.encoder.pushTransform((const float*)transform);
            math::vec3 center{};
            dd.encoder.drawCircle(Axis::X, center.x, center.y, center.z, radius);
            dd.encoder.drawCircle(Axis::Y, center.x, center.y, center.z, radius);
            dd.encoder.drawCircle(Axis::Z, center.x, center.y, center.z, radius);
        
        }
        draw_probe_capture_point(dd, probe, world_transform);
    }

    if(e.all_of<volume_component>() && em.gizmos.show_volume)
    {
        const auto& volume_comp = e.get<volume_component>();
        if(volume_comp.mode == volume_mode::local)
        {
            const auto& volume = volume_comp.get_local_bounds();
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.pushTransform((const float*)world_transform);
            dd.encoder.setColor(0x11ffff00);
            dd.encoder.setWireframe(false);

            dd.encoder.setState(true, false, true);

            {

                bx::Aabb aabb;
                aabb.min = vec3_to_bx(volume.min);
                aabb.max = vec3_to_bx(volume.max);
                dd.encoder.draw(aabb);
            }
            {
                dd.encoder.setColor(0xff00ff00);

                dd.encoder.setWireframe(true);
                bx::Aabb aabb;
                aabb.min = vec3_to_bx(volume.min);
                aabb.max = vec3_to_bx(volume.max);
                dd.encoder.draw(aabb);
            }
            {
                dd.encoder.setWireframe(false);
                dd.encoder.setColor(0x1100ff00);

                bx::Aabb aabb;
                aabb.min = vec3_to_bx(volume.min - volume_comp.blend_distance);
                aabb.max = vec3_to_bx(volume.max + volume_comp.blend_distance);
                dd.encoder.draw(aabb);
            }

            dd.encoder.setState(false, false, true);

            dd.encoder.popTransform();
        }
    }

    if(e.all_of<decal_component>() && em.gizmos.show_decal)
    {
        const auto& decal = e.get<decal_component>();
        // The unit box stretched to the decal's size and depth, under the entity's transform.
        const math::mat4 box_transform = decal.get_box_to_world(world_transform);
        DebugDrawEncoderScopePush scope(dd.encoder);
        dd.encoder.pushTransform(glm::value_ptr(box_transform));
        dd.encoder.setWireframe(true);
        dd.encoder.setColor(0xff40c0ff);
        bx::Aabb box;
        box.min = bx::Vec3(-0.5f, -0.5f, -0.5f);
        box.max = bx::Vec3(0.5f, 0.5f, 0.5f);
        dd.encoder.draw(box);
        // The face it projects from, filled faintly, and an arrow along its projection.
        dd.encoder.setWireframe(false);
        dd.encoder.setState(true, false, true);
        dd.encoder.setColor(0x3340c0ff);
        bx::Aabb face;
        face.min = bx::Vec3(-0.5f, -0.5f, -0.5f);
        face.max = bx::Vec3(0.5f, 0.5f, -0.5f);
        dd.encoder.draw(face);
        dd.encoder.setState(false, false, true);
        dd.encoder.popTransform();
        const math::vec3 center = math::vec3(box_transform[3]);
        const math::vec3 forward = math::vec3(box_transform[2]);
        const float arrow_length = std::max(math::length(forward) * 0.5f, 0.05f);
        const math::vec3 direction = math::length(forward) > 0.0f ? math::normalize(forward) : math::vec3(0.0f, 0.0f, 1.0f);
        dd.encoder.setColor(0xff40c0ff);
        const math::vec3 from = center - direction * arrow_length;
        const math::vec3 tip = center + direction * arrow_length * 0.6f;
        bx::Cylinder shaft = {vec3_to_bx(from), vec3_to_bx(tip), arrow_length * 0.03f};
        dd.encoder.draw(shaft);
        bx::Cone cone = {vec3_to_bx(tip), vec3_to_bx(center + direction * arrow_length), arrow_length * 0.1f};
        dd.encoder.draw(cone);
    }

    if(e.all_of<fog_volume_component>() && em.gizmos.show_volume)
    {
        const auto& volume_comp = e.get<fog_volume_component>();
        // The unit shape (box -1..1 or unit sphere) stretched by the extents, under the entity's transform.
        const math::mat4 shape_transform =
            world_transform.get_matrix() * glm::scale(math::mat4(1.0f), volume_comp.settings.extents);
        DebugDrawEncoderScopePush scope(dd.encoder);
        dd.encoder.pushTransform(glm::value_ptr(shape_transform));
        dd.encoder.setColor(0xffffc040);
        dd.encoder.setWireframe(true);
        if(volume_comp.settings.shape == fog_volume_shape::ellipsoid)
        {
            dd.encoder.drawCircle(Axis::X, 0.0f, 0.0f, 0.0f, 1.0f);
            dd.encoder.drawCircle(Axis::Y, 0.0f, 0.0f, 0.0f, 1.0f);
            dd.encoder.drawCircle(Axis::Z, 0.0f, 0.0f, 0.0f, 1.0f);
        }
        else
        {
            bx::Aabb aabb;
            aabb.min = bx::Vec3(-1.0f, -1.0f, -1.0f);
            aabb.max = bx::Vec3(1.0f, 1.0f, 1.0f);
            dd.encoder.draw(aabb);
        }
        dd.encoder.popTransform();
    }

    if(e.all_of<nav_mesh_volume_component>() && em.gizmos.show_nav_volume)
    {
        draw_nav_volume(ctx, e, dd);
    }

    if(e.all_of<nav_obstacle_component>() && em.gizmos.show_nav_volume)
    {
        draw_nav_obstacle(ctx, e, dd);
    }

    if(e.all_of<nav_link_component, transform_component>() && em.gizmos.show_nav_volume)
    {
        draw_nav_link(ctx, e, dd);
    }

    if(e.all_of<nav_area_component>() && em.gizmos.show_nav_volume)
    {
        draw_nav_area(ctx, e, dd);
    }

    if(e.all_of<nav_build_around_component, transform_component>() && em.gizmos.show_nav_volume)
    {
        draw_nav_build_around(e, dd);
    }

    if(e.all_of<nav_agent_component>() && em.gizmos.show_nav_agent)
    {
        draw_nav_agent(ctx, e, dd);
    }

    if(e.all_of<model_component>() && em.gizmos.show_model_bounds)
    {
        draw_model_bounds(e.get<model_component>(), em.gizmos, cam, dd, dd_2d);
    }

    if(e.all_of<text_component>() && em.gizmos.show_text)
    {
        const auto& frustum = cam.get_frustum();
        const auto& text_comp = e.get<text_component>();
        auto bbox = text_comp.get_bounds();
        if(frustum.test_obb(bbox, world_transform))
        {
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.setColor(0xff00ffff);
            dd.encoder.setWireframe(true);
            dd.encoder.pushTransform((const float*)world_transform);
            bx::Aabb aabb;
            aabb.min = vec3_to_bx(bbox.min);
            aabb.max = vec3_to_bx(bbox.max);
            dd.encoder.draw(aabb);
            dd.encoder.popTransform();
        }
    }

    if(e.all_of<particle_emitter_component>() && em.gizmos.show_particle_emitter)
    {
        const auto& frustum = cam.get_frustum();
        const auto& particle_emitter_comp = e.get<particle_emitter_component>();
        
        // Draw world bounds
        if(em.gizmos.show_particle_emitter_bounds)
        {
            const auto& bounds = particle_emitter_comp.get_world_bounds();
            if(frustum.test_aabb(bounds))
            {
                DebugDrawEncoderScopePush scope(dd.encoder);
                dd.encoder.setColor(0xff00ffff);
                dd.encoder.setWireframe(true);
                bx::Aabb aabb;
                aabb.min = vec3_to_bx(bounds.min);
                aabb.max = vec3_to_bx(bounds.max);
                dd.encoder.draw(aabb);
            }
            // Mesh particles cull by the box their meshes fill.
            const auto& mesh_bounds = particle_emitter_comp.get_mesh_bounds();
            if(particle_emitter_comp.is_mesh_render() && mesh_bounds.is_populated() && frustum.test_aabb(mesh_bounds))
            {
                DebugDrawEncoderScopePush scope(dd.encoder);
                dd.encoder.setColor(0xff80ff80);
                dd.encoder.setWireframe(true);
                bx::Aabb aabb;
                aabb.min = vec3_to_bx(mesh_bounds.min);
                aabb.max = vec3_to_bx(mesh_bounds.max);
                dd.encoder.draw(aabb);
            }
        }

        if(em.gizmos.show_particle_emitter_forces)
        {
            draw_emitter_forces(dd, particle_emitter_comp, world_transform);
        }

        // Draw emission shape
        if(em.gizmos.show_particle_emitter_shape)
        {
            DebugDrawEncoderScopePush scope(dd.encoder);
            dd.encoder.setColor(0xffff8000); // Orange color for emission shape
            dd.encoder.setWireframe(true);
            dd.encoder.pushTransform((const float*)world_transform);
            
            const auto shape = particle_emitter_comp.get_shape();
            const auto scale = particle_emitter_comp.get_shape_scale();
            const auto position = particle_emitter_comp.get_shape_position();
            const auto direction = particle_emitter_comp.get_direction();
            const float shape_size = 1.0f; // Base size for visualization
            
            switch(shape)
            {
                case ps_soa::emitter_shape::sphere:
                {
                    auto transform = math::translate(math::mat4(1.0f), position) * math::scale(math::mat4(1.0f), scale);
                    dd.encoder.pushTransform(math::value_ptr(transform));

                    // Draw a wireframe sphere
                    math::vec3 center{0.0f, 0.0f, 0.0f};
                    dd.encoder.drawCircle(Axis::X, center.x, center.y, center.z, shape_size);
                    dd.encoder.drawCircle(Axis::Y, center.x, center.y, center.z, shape_size);
                    dd.encoder.drawCircle(Axis::Z, center.x, center.y, center.z, shape_size);

                    dd.encoder.popTransform();
                    break;
                }
                case ps_soa::emitter_shape::hemisphere:
                {
                    auto transform = math::translate(math::mat4(1.0f), position) * math::scale(math::mat4(1.0f), scale);
                    dd.encoder.pushTransform(math::value_ptr(transform));

                    // Draw hemisphere (half sphere facing up)
                    math::vec3 center{0.0f, 0.0f, 0.0f};
                    
                    // Draw the base circle (full circle at Y=0)
                    dd.encoder.drawCircle(Axis::Y, center.x, center.y, center.z, shape_size);
                    
                    // Draw vertical arcs to form the hemisphere dome
                    // Each arc goes from one side of the base circle, over the top, to the other side
                    const int num_arcs = 8; // Number of vertical arcs around the hemisphere
                    for(int i = 0; i < num_arcs; ++i)
                    {
                        const float angle = (3.14159265f * static_cast<float>(i)) / static_cast<float>(num_arcs);
                        const float cos_a = math::cos(angle);
                        const float sin_a = math::sin(angle);
                        
                        // Position each arc at a different point around the base circle
                        // and draw a 180-degree arc that goes up and over
                        const float x_pos = cos_a * shape_size;
                        const float z_pos = sin_a * shape_size;
                        
                        // Draw arc in the plane that contains the Y axis and the radial direction
                        // We need to use moveTo/lineTo to manually create the hemisphere arcs
                        const int arc_segments = 16;
                        bool first_point = true;
                        
                        for(int j = 0; j <= arc_segments; ++j)
                        {
                            const float arc_angle = (3.14159265f * static_cast<float>(j)) / static_cast<float>(arc_segments);
                            const float y = shape_size * math::sin(arc_angle);
                            const float radius_at_height = shape_size * math::cos(arc_angle);
                            
                            const float x = cos_a * radius_at_height;
                            const float z = sin_a * radius_at_height;
                            
                            if(first_point)
                            {
                                dd.encoder.moveTo(x, y, z);
                                first_point = false;
                            }
                            else
                            {
                                dd.encoder.lineTo(x, y, z);
                            }
                        }
                    }
                    
                    // Draw horizontal circles at different heights to show the hemisphere shape
                    const int num_horizontal_circles = 2;
                    for(int i = 1; i <= num_horizontal_circles; ++i)
                    {
                        const float height_ratio = static_cast<float>(i) / static_cast<float>(num_horizontal_circles + 1);
                        const float y_pos = shape_size * height_ratio;
                        const float radius_at_height = shape_size * math::sqrt(1.0f - height_ratio * height_ratio);
                        
                        // Draw circles at different heights
                        dd.encoder.drawCircle(Axis::Y, center.x, y_pos, center.z, radius_at_height);
                    }

                    dd.encoder.popTransform();
                    break;
                }
                case ps_soa::emitter_shape::circle:
                {
                    auto transform = math::translate(math::mat4(1.0f), position) * math::scale(math::mat4(1.0f), scale);
                    dd.encoder.pushTransform(math::value_ptr(transform));

                    // Draw a circle in the XZ plane
                    math::vec3 center{0.0f, 0.0f, 0.0f};
                    dd.encoder.drawCircle(Axis::Y, center.x, center.y, center.z, shape_size);

                    dd.encoder.popTransform();
                    break;
                }
                case ps_soa::emitter_shape::box:
                {
                    // Draw a box
                    const float half_size = shape_size;
                    bx::Aabb box_aabb;
                    box_aabb.min = {-half_size * scale.x + position.x, -half_size * scale.y + position.y, -half_size * scale.z + position.z};
                    box_aabb.max = {half_size * scale.x + position.x, half_size * scale.y + position.y, half_size * scale.z + position.z};
                    dd.encoder.draw(box_aabb);
                    break;
                }
                case ps_soa::emitter_shape::rect:
                {
                    // Draw a rectangle in the XZ plane
                    const float half_size = shape_size;
                    bx::Aabb rect_aabb;
                    rect_aabb.min = {-half_size * scale.x + position.x, -0.01f, -half_size * scale.z + position.z};
                    rect_aabb.max = {half_size * scale.x + position.x, 0.01f, half_size * scale.z + position.z};
                    dd.encoder.draw(rect_aabb);
                    break;
                }
                case ps_soa::emitter_shape::cone:
                {
                    auto transform = math::translate(math::mat4(1.0f), position) * math::scale(math::mat4(1.0f), scale);
                    dd.encoder.pushTransform(math::value_ptr(transform));
                    // The base disc, and the slant its rim launches along (the cone angle from straight up).
                    const float angle = math::radians(math::clamp(particle_emitter_comp.get_cone_angle(), 0.0f, 90.0f));
                    const float rim = shape_size + math::sin(angle) * shape_size;
                    const float height = math::cos(angle) * shape_size;
                    dd.encoder.drawCircle(Axis::Y, 0.0f, 0.0f, 0.0f, shape_size);
                    dd.encoder.drawCircle(Axis::Y, 0.0f, height, 0.0f, rim);
                    constexpr int slant_lines = 4;
                    for(int i = 0; i < slant_lines; ++i)
                    {
                        const float turn = math::two_pi<float>() * float(i) / float(slant_lines);
                        dd.encoder.moveTo(math::cos(turn) * shape_size, 0.0f, math::sin(turn) * shape_size);
                        dd.encoder.lineTo(math::cos(turn) * rim, height, math::sin(turn) * rim);
                    }
                    dd.encoder.popTransform();
                    break;
                }
                case ps_soa::emitter_shape::line:
                {
                    auto transform = math::translate(math::mat4(1.0f), position) * math::scale(math::mat4(1.0f), scale);
                    dd.encoder.pushTransform(math::value_ptr(transform));
                    dd.encoder.moveTo(-shape_size, 0.0f, 0.0f);
                    dd.encoder.lineTo(shape_size, 0.0f, 0.0f);
                    dd.encoder.popTransform();
                    break;
                }
                case ps_soa::emitter_shape::torus:
                {
                    auto transform = math::translate(math::mat4(1.0f), position) * math::scale(math::mat4(1.0f), scale);
                    dd.encoder.pushTransform(math::value_ptr(transform));
                    // The ring, its inner and outer edges, and the tube's cross-sections on the axes.
                    const float tube = math::max(particle_emitter_comp.get_torus_thickness(), 0.0f) * shape_size;
                    dd.encoder.drawCircle(Axis::Y, 0.0f, 0.0f, 0.0f, shape_size);
                    dd.encoder.drawCircle(Axis::Y, 0.0f, 0.0f, 0.0f, shape_size + tube);
                    if(tube < shape_size)
                    {
                        dd.encoder.drawCircle(Axis::Y, 0.0f, 0.0f, 0.0f, shape_size - tube);
                    }
                    if(tube > 0.0f)
                    {
                        dd.encoder.drawCircle(Axis::Z, shape_size, 0.0f, 0.0f, tube);
                        dd.encoder.drawCircle(Axis::Z, -shape_size, 0.0f, 0.0f, tube);
                        dd.encoder.drawCircle(Axis::X, 0.0f, 0.0f, shape_size, tube);
                        dd.encoder.drawCircle(Axis::X, 0.0f, 0.0f, -shape_size, tube);
                    }
                    dd.encoder.popTransform();
                    break;
                }
                case ps_soa::emitter_shape::mesh:
                {
                    // The spawn mesh's box, once its mesh has loaded.
                    const auto& mesh_data = particle_emitter_comp.get_desc().emission.mesh;
                    if(!mesh_data)
                    {
                        break;
                    }
                    auto transform = math::translate(math::mat4(1.0f), position) * math::scale(math::mat4(1.0f), scale);
                    dd.encoder.pushTransform(math::value_ptr(transform));
                    bx::Aabb mesh_aabb;
                    mesh_aabb.min = vec3_to_bx(mesh_data->bounds.min);
                    mesh_aabb.max = vec3_to_bx(mesh_data->bounds.max);
                    dd.encoder.draw(mesh_aabb);
                    dd.encoder.popTransform();
                    break;
                }
                default:
                    break;
            }
            
            if(em.gizmos.show_particle_emitter_direction)
            {
                // Draw direction indicators
                dd.encoder.setColor(0xff00ff00); // Green color for direction
                const float arrow_length = shape_size * 0.5f;
                const float arrow_head_size = arrow_length * 0.2f;
                
                switch(direction)
                {
                    case ps_soa::emitter_direction::up:
                    {
                        // Draw upward arrows
                        dd.encoder.moveTo(0.0f, 0.0f, 0.0f);
                        dd.encoder.lineTo(0.0f, arrow_length, 0.0f);
                        // Arrow head
                        dd.encoder.moveTo(0.0f, arrow_length, 0.0f);
                        dd.encoder.lineTo(-arrow_head_size, arrow_length - arrow_head_size, 0.0f);
                        dd.encoder.moveTo(0.0f, arrow_length, 0.0f);
                        dd.encoder.lineTo(arrow_head_size, arrow_length - arrow_head_size, 0.0f);
                        dd.encoder.moveTo(0.0f, arrow_length, 0.0f);
                        dd.encoder.lineTo(0.0f, arrow_length - arrow_head_size, -arrow_head_size);
                        dd.encoder.moveTo(0.0f, arrow_length, 0.0f);
                        dd.encoder.lineTo(0.0f, arrow_length - arrow_head_size, arrow_head_size);
                        break;
                    }
                    case ps_soa::emitter_direction::outward:
                    {
                        // Draw multiple outward arrows
                        const int num_arrows = 6;
                        for(int i = 0; i < num_arrows; ++i)
                        {
                            const float angle =
                                (2.0f * 3.14159265f * static_cast<float>(i)) / static_cast<float>(num_arrows);
                            const float cos_a = math::cos(angle);
                            const float sin_a = math::sin(angle);
                            
                            // Arrow shaft
                            dd.encoder.moveTo(cos_a * shape_size * 0.3f, 0.0f, sin_a * shape_size * 0.3f);
                            dd.encoder.lineTo(cos_a * arrow_length, 0.0f, sin_a * arrow_length);
                            
                            // Arrow head
                            const float head_x = cos_a * arrow_length;
                            const float head_z = sin_a * arrow_length;
                            const float back_x = cos_a * (arrow_length - arrow_head_size);
                            const float back_z = sin_a * (arrow_length - arrow_head_size);
                            
                            dd.encoder.moveTo(head_x, 0.0f, head_z);
                            dd.encoder.lineTo(back_x - sin_a * arrow_head_size * 0.5f,
                                              0.0f,
                                              back_z + cos_a * arrow_head_size * 0.5f);
                            dd.encoder.moveTo(head_x, 0.0f, head_z);
                            dd.encoder.lineTo(back_x + sin_a * arrow_head_size * 0.5f,
                                              0.0f,
                                              back_z - cos_a * arrow_head_size * 0.5f);
                            dd.encoder.moveTo(head_x, 0.0f, head_z);
                            dd.encoder.lineTo(back_x, arrow_head_size * 0.5f, back_z);
                        }
                        break;
                    }
                    case ps_soa::emitter_direction::inward:
                    {
                        // Draw multiple inward arrows
                        const int num_arrows = 6;
                        for(int i = 0; i < num_arrows; ++i)
                        {
                            const float angle =
                                (2.0f * 3.14159265f * static_cast<float>(i)) / static_cast<float>(num_arrows);
                            const float cos_a = math::cos(angle);
                            const float sin_a = math::sin(angle);
                            
                            // Arrow shaft
                            dd.encoder.moveTo(cos_a * shape_size * 0.3f, 0.0f, sin_a * shape_size * 0.3f);
                            dd.encoder.lineTo(cos_a * arrow_length, 0.0f, sin_a * arrow_length);
                            
                            // Arrow head
                            const float head_x = cos_a * arrow_length;
                            const float head_z = sin_a * arrow_length;
                            const float back_x = cos_a * (arrow_length - arrow_head_size);
                            const float back_z = sin_a * (arrow_length - arrow_head_size);
                            
                            dd.encoder.moveTo(head_x, 0.0f, head_z);
                            dd.encoder.lineTo(back_x - sin_a * arrow_head_size * 0.5f,
                                              0.0f,
                                              back_z + cos_a * arrow_head_size * 0.5f);
                            dd.encoder.moveTo(head_x, 0.0f, head_z);
                            dd.encoder.lineTo(back_x + sin_a * arrow_head_size * 0.5f,
                                              0.0f,
                                              back_z - cos_a * arrow_head_size * 0.5f);
                            dd.encoder.moveTo(head_x, 0.0f, head_z);
                            dd.encoder.lineTo(back_x, arrow_head_size * 0.5f, back_z);
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
            
            dd.encoder.popTransform();
        }
    }

    if(em.gizmos.show_component_gizmos)
    {
        hpp::for_each_tuple_type<all_inspectable_components>(
            [&](auto index)
            {
                using ctype = std::tuple_element_t<decltype(index)::value, all_inspectable_components>;
                auto component = e.try_get<ctype>();
                if(!component)
                {
                    return;
                }
                auto var_comp = entt::forward_as_meta(*component);
                ::unravel::draw_gizmo_var(ctx, var_comp, cam, dd, dd_2d);
            });
    }
}



void gizmo_entity::draw_billboard(rtti::context& ctx, entt::meta_any& var, const camera& cam, gfx::dd_raii& dd)
{
    auto e = var.cast<entt::handle>();

    if(!e || !e.all_of<transform_component>())
        return;


    auto& tm = ctx.get_cached<thumbnail_manager>();

    auto& em = ctx.get_cached<editing_manager>();

    auto& transform_comp = e.get<transform_component>();
    const auto& world_transform = transform_comp.get_transform_global();

    constexpr float MIN_VISIBLE_DISTANCE = 1.0f;
    constexpr float MIN_FADE_RANGE = 0.5f;

    constexpr float MAX_VISIBLE_DISTANCE = 50.0f;
    constexpr float MAX_FADE_RANGE = 25.0f;

    auto dist = math::distance(world_transform.get_position(), cam.get_position());
    
    // Calculate distance-based alpha: full visibility in range (MIN_VISIBLE_DISTANCE - MAX_VISIBLE_DISTANCE), fade outside
    float distance_alpha = 1.0f;
    if(dist < MIN_VISIBLE_DISTANCE)
    {
        // Fade from 0 to 1 as distance goes from (MIN_VISIBLE_DISTANCE - MIN_FADE_RANGE) to MIN_VISIBLE_DISTANCE
        float fade_start = MIN_VISIBLE_DISTANCE - MIN_FADE_RANGE;
        distance_alpha = math::clamp((dist - fade_start) / MIN_FADE_RANGE, 0.0f, 1.0f);
    }
    else if(dist > MAX_VISIBLE_DISTANCE)
    {
        // Fade from 1 to 0 as distance goes from MAX_VISIBLE_DISTANCE to (MAX_VISIBLE_DISTANCE + MAX_FADE_RANGE)
        distance_alpha = math::clamp(1.0f - (dist - MAX_VISIBLE_DISTANCE) / MAX_FADE_RANGE, 0.0f, 1.0f);
    }
    // else: dist is in range [MIN_VISIBLE_DISTANCE, MAX_VISIBLE_DISTANCE], keep distance_alpha = 1.0f

    auto alpha = em.billboard_data.opacity * distance_alpha;
    
    // Early return if completely transparent
    if(alpha <= 0.0f)
        return;

    auto col = math::color::white();

    float tint = 1.0f;
    if(!transform_comp.is_active_global())
    {
        tint *= 0.5f;
    }

    auto icon = tm.get_gizmo_icon(e);

    if(e.all_of<light_component>())
    {
        const auto& light_comp = e.get<light_component>();
        const auto& light = light_comp.get_light();
        col = light.get_display_color();
        // A disabled light dims its icon like an inactive entity.
        if(!light_comp.is_enabled())
        {
            tint *= 0.5f;
        }
    }

    if(!cam.test_billboard(em.billboard_data.size, world_transform))
        return; // completely outside -> skip draw

    if(icon)
    {
        dd.encoder.setState(em.billboard_data.depth_aware, false, true);
        col.value.a = alpha;

        col.value *= tint;
        dd.encoder.setColor(col);

        gfx::draw_billboard(dd.encoder,
                            icon->native_handle(),
                            vec3_to_bx(world_transform.get_position()),
                            vec3_to_bx(cam.get_position()),
                            vec3_to_bx(cam.z_unit_axis()),
                            em.billboard_data.size);
        dd.encoder.setColor(0xffffffff);

        dd.encoder.setState(true, true, true);
    }
}
} // namespace unravel
