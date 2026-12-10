#include "inspector_navigation.h"
#include "inspectors.h"

#include <editor/hub/hub.h>
#include <editor/hub/panels/navigation_panel/navigation_panel.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/navigation/nav_bake_service.h>
#include <editor/navigation/nav_editing.h>

#include <engine/ecs/components/transform_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/ecs/systems/nav_agent_system.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_obstacles.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_volume_build.h>
#include <engine/navigation/nav_world.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/play_mode.h>
#include <engine/settings/settings.h>

#include <algorithm>

namespace unravel
{

namespace
{
constexpr const char* NAV_SETTINGS_HINT = "Navigation";

auto get_project_areas(rtti::context& ctx) -> std::vector<nav_area_type>
{
    if(ctx.has<settings>() && !ctx.get<settings>().navigation.areas.empty())
    {
        return ctx.get<settings>().navigation.areas;
    }
    return get_builtin_nav_areas();
}

auto find_volume_status(rtti::context& ctx, const nav_mesh_volume_component& volume) -> const nav_volume_status*
{
    const auto owner = volume.get_owner();
    if(!owner)
    {
        return nullptr;
    }
    const auto& statuses = ctx.get_cached<nav_bake_service>().get_statuses();
    const auto found = std::find_if(statuses.begin(),
                                    statuses.end(),
                                    [&](const nav_volume_status& status)
                                    {
                                        return status.entity == owner.entity();
                                    });
    return found != statuses.end() ? &*found : nullptr;
}

/// The banner over the volume's rows: where its mesh stands, and its problems.
void draw_volume_state(rtti::context& ctx, const nav_volume_status& status)
{
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    const bool is_trouble = status.state == nav_volume_state::failed || status.state == nav_volume_state::stale ||
                            !status.problems.empty();
    const char* icon = status.state == nav_volume_state::ready       ? ICON_MDI_CHECK_CIRCLE
                       : status.state == nav_volume_state::building  ? ICON_MDI_PROGRESS_CLOCK
                       : is_trouble                                  ? ICON_MDI_ALERT
                                                                     : ICON_MDI_SIGN_DIRECTION;
    const ImU32 color = status.state == nav_volume_state::failed ? imgui_style::get_error_color_u32()
                        : is_trouble                             ? imgui_style::get_warning_color_u32()
                                                                 : ImGui::GetColorU32(ImGuiCol_CheckMark);
    std::string message = describe_nav_volume_status(status);
    for(const auto& problem : status.problems)
    {
        message += " " + problem;
    }
    draw_inspector_banner("##nav_volume_state",
                          icon,
                          color,
                          fmt::format("Navigation: {}", get_nav_volume_state_name(status.state)),
                          message,
                          [&]()
                          {
                              draw_nav_volume_buttons(ctx, status, is_playing);
                              ImGui::SameLine();
                              if(ImGui::Button("Window"))
                              {
                                  ctx.get_cached<hub>().get_panels().get_navigation_panel().show(true);
                              }
                              ImGui::SetItemTooltip("%s", "Opens the Navigation window, with every volume of the scene.");
                          });
}

/// The settings the volume's tiles are built with for each agent type, derived from the project's: read-only.
void draw_derived_settings(rtti::context& ctx, const nav_mesh_volume_component& volume)
{
    if(!ImGui::TreeNodeEx("Advanced", ImGuiTreeNodeFlags_SpanAvailWidth))
    {
        ImGui::SetItemTooltip("%s",
                              "The settings the tiles are built with, derived from the agent types and the Detail. They "
                              "are not set by hand.");
        return;
    }
    const auto project = get_nav_project_settings(ctx);
    const auto& types = project.agent_types;
    const float tile_size = project.tile_size;
    for(uint32_t index = 0; index < uint32_t(types.size()); ++index)
    {
        if(!volume.agent_types.has(index))
        {
            continue;
        }
        const auto config = make_nav_build_config(types[index], volume.detail, tile_size);
        ImGui::SeparatorText(types[index].name.c_str());
        ImGui::TextDisabled("Tile %.0f m, %d voxels across.", config.tile_size, config.tile_cells);
        ImGui::TextDisabled("Voxel %.3f m across, %.3f m high.", config.cell_size, config.cell_height);
        ImGui::TextDisabled("Clearance %d, step %d, radius %d voxels.",
                            config.walkable_height,
                            config.walkable_climb,
                            config.walkable_radius);
        ImGui::TextDisabled("Slope up to %.0f degrees.", config.walkable_slope);
        ImGui::TextDisabled("Regions under %d voxels dropped, under %d merged.",
                            config.min_region_area,
                            config.merge_region_area);
    }
    ImGui::TreePop();
}
} // namespace

auto get_nav_agent_type_mask_text(rtti::context& ctx, const nav_agent_type_mask& mask) -> std::string
{
    const auto types = get_nav_project_settings(ctx).agent_types;
    std::string text;
    size_t count = 0;
    for(uint32_t index = 0; index < uint32_t(types.size()); ++index)
    {
        if(mask.has(index))
        {
            text += (count == 0 ? "" : ", ") + types[index].name;
            ++count;
        }
    }
    if(count == 0)
    {
        return "None";
    }
    return count == types.size() ? std::string("All") : text;
}

auto inspector_nav_mesh_volume_component::inspect(rtti::context& ctx,
                                                  entt::meta_any& var,
                                                  const meta_any_proxy& var_proxy,
                                                  const var_info& info,
                                                  const entt::meta_custom& custom) -> inspect_result
{
    const auto& volume = var.cast<const nav_mesh_volume_component&>();
    if(const auto* status = find_volume_status(ctx, volume))
    {
        draw_volume_state(ctx, *status);
    }
    row_notes notes(var.base().data());
    const size_t type_count = get_nav_project_settings(ctx).agent_types.size();
    const uint32_t known_types = type_count >= 32 ? ~0u : (1u << type_count) - 1u;
    if((volume.agent_types.bits & known_types) == 0)
    {
        notes.add("agent_types", {true, "The volume builds for no agent type: pick at least one."});
    }
    const math::vec3 size = math::abs(volume.size);
    if(size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f)
    {
        notes.add("size", {true, "A box with no width, height or depth covers no tile."});
    }
    notes.draw_summary(var.type());
    auto result = inspect_var_properties(ctx, var, var_proxy, info, custom);
    draw_derived_settings(ctx, volume);
    return result;
}

auto inspector_nav_agent_type_mask::inspect(rtti::context& ctx,
                                            entt::meta_any& var,
                                            const meta_any_proxy& var_proxy,
                                            const var_info& info,
                                            const entt::meta_custom& custom) -> inspect_result
{
    (void)var_proxy;
    (void)custom;
    auto& data = var.cast<nav_agent_type_mask&>();
    inspect_result result{};
    std::string preview = get_nav_agent_type_mask_text(ctx, data);
    if(ImGui::CalcTextSize(preview.c_str()).x > ImGui::GetContentRegionAvail().x)
    {
        preview = "Mixed...";
    }
    ImGui::BeginDisabled(info.read_only);
    if(ImGui::BeginCombo("##agent_types", preview.c_str()))
    {
        if(ImGui::MenuItemIcon(ICON_MDI_PENCIL, "Edit Agent Types..."))
        {
            ctx.get_cached<hub>().open_project_settings(ctx, NAV_SETTINGS_HINT);
        }
        ImGui::Separator();
        ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
        const auto types = get_nav_project_settings(ctx).agent_types;
        const uint32_t all = types.size() >= 32 ? ~0u : (1u << types.size()) - 1u;
        if(ImGui::MenuItem("None", nullptr, (data.bits & all) == 0))
        {
            data.bits = 0;
            result.changed = true;
        }
        if(ImGui::MenuItem("All", nullptr, (data.bits & all) == all))
        {
            data.bits = ~0u;
            result.changed = true;
        }
        ImGui::Separator();
        for(uint32_t index = 0; index < uint32_t(types.size()); ++index)
        {
            ImGui::PushID(int(index));
            if(ImGui::MenuItem(types[index].name.c_str(), nullptr, data.has(index)))
            {
                data.bits ^= 1u << index;
                result.changed = true;
            }
            ImGui::PopID();
        }
        ImGui::PopItemFlag();
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    result.edit_finished |= result.changed;
    return result;
}

auto inspector_nav_area_ref::inspect(rtti::context& ctx,
                                     entt::meta_any& var,
                                     const meta_any_proxy& var_proxy,
                                     const var_info& info,
                                     const entt::meta_custom& custom) -> inspect_result
{
    (void)var_proxy;
    (void)custom;
    auto& data = var.cast<nav_area_ref&>();
    inspect_result result{};
    const auto areas = get_project_areas(ctx);
    const auto swatch = [](const nav_area_type& area)
    {
        const ImVec4 color(area.color.value.r, area.color.value.g, area.color.value.b, 1.0f);
        const float size = ImGui::GetFrameHeight() * 0.6f;
        ImGui::ColorButton("##swatch", color, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker, ImVec2(size, size));
        ImGui::SameLine();
    };
    const bool is_known = data.index < areas.size();
    std::string preview = is_known ? areas[data.index].name : fmt::format("Area {} (removed)", data.index);
    ImGui::BeginDisabled(info.read_only);
    if(is_known)
    {
        swatch(areas[data.index]);
    }
    if(ImGui::BeginCombo("##area", preview.c_str()))
    {
        if(ImGui::MenuItemIcon(ICON_MDI_PENCIL, "Edit Areas..."))
        {
            ctx.get_cached<hub>().open_project_settings(ctx, NAV_SETTINGS_HINT);
        }
        ImGui::Separator();
        for(size_t index = 0; index < areas.size(); ++index)
        {
            ImGui::PushID(int(index));
            swatch(areas[index]);
            const std::string label = fmt::format("{} (cost {:.2g})", areas[index].name, areas[index].cost);
            if(ImGui::Selectable(label.c_str(), data.index == index))
            {
                data.index = uint8_t(index);
                result.changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if(!is_known)
    {
        ImGui::SetItemTooltip("%s", "The project has no area with this number any more: pick one.");
    }
    result.edit_finished |= result.changed;
    return result;
}

auto inspector_nav_agent_type_ref::inspect(rtti::context& ctx,
                                           entt::meta_any& var,
                                           const meta_any_proxy& var_proxy,
                                           const var_info& info,
                                           const entt::meta_custom& custom) -> inspect_result
{
    (void)var_proxy;
    (void)custom;
    auto& data = var.cast<nav_agent_type_ref&>();
    inspect_result result{};
    const auto types = get_nav_project_settings(ctx).agent_types;
    const bool is_known = data.index < types.size();
    const std::string preview = is_known ? types[data.index].name : fmt::format("Agent Type {} (removed)", data.index);
    ImGui::BeginDisabled(info.read_only);
    if(ImGui::BeginCombo("##agent_type", preview.c_str()))
    {
        if(ImGui::MenuItemIcon(ICON_MDI_PENCIL, "Edit Agent Types..."))
        {
            ctx.get_cached<hub>().open_project_settings(ctx, NAV_SETTINGS_HINT);
        }
        ImGui::Separator();
        for(size_t index = 0; index < types.size(); ++index)
        {
            ImGui::PushID(int(index));
            const std::string label = fmt::format("{} (radius {:.2g} m, height {:.2g} m)",
                                                  types[index].name,
                                                  types[index].radius,
                                                  types[index].height);
            if(ImGui::Selectable(label.c_str(), data.index == index))
            {
                data.index = uint32_t(index);
                result.changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if(!is_known)
    {
        ImGui::SetItemTooltip("%s", "The project has no agent type with this number any more: pick one.");
    }
    result.edit_finished |= result.changed;
    return result;
}

namespace
{
auto get_nav_agent_status_text(nav_agent_status status) -> const char*
{
    switch(status)
    {
        case nav_agent_status::idle:
            return "Idle";
        case nav_agent_status::waiting:
            return "Waiting for its path";
        case nav_agent_status::moving:
            return "Moving";
        case nav_agent_status::arrived:
            return "Arrived";
        case nav_agent_status::failed:
            return "Failed";
        case nav_agent_status::stuck:
            return "Stuck";
        case nav_agent_status::off_mesh:
            return "Off the mesh";
        case nav_agent_status::on_link:
            return "Crossing a link";
    }
    return "Idle";
}

/// The line over the agent's rows while the game plays: what its walk is doing, and why when it went wrong.
void draw_nav_agent_state(rtti::context& ctx, const nav_agent_component& agent)
{
    if(!ctx.has<play_mode>() || !ctx.get_cached<play_mode>().is_active() || !ctx.has<nav_agent_system>())
    {
        return;
    }
    const nav_agent_state* state = ctx.get_cached<nav_agent_system>().get_crowd().get_state(agent.get_crowd_id());
    if(state == nullptr)
    {
        ImGui::TextDisabled("%s", "It joins the crowd at its first step.");
        return;
    }
    const bool is_trouble = state->status == nav_agent_status::failed || state->status == nav_agent_status::stuck ||
                            state->status == nav_agent_status::off_mesh;
    const char* icon = is_trouble                                    ? ICON_MDI_ALERT
                       : state->status == nav_agent_status::arrived ? ICON_MDI_CHECK_CIRCLE
                                                                     : ICON_MDI_WALK;
    std::string line = fmt::format("{} {}", icon, get_nav_agent_status_text(state->status));
    if(state->status == nav_agent_status::moving || state->status == nav_agent_status::waiting)
    {
        line += fmt::format(", {:.1f} m to go at {:.1f} m/s", state->remaining_distance, math::length(state->velocity));
    }
    if(state->follow_key != 0)
    {
        line += ", following a target";
    }
    if(is_trouble)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram));
    }
    ImGui::TextWrapped("%s", line.c_str());
    if(is_trouble)
    {
        ImGui::PopStyleColor();
    }
    if(!state->reason.empty())
    {
        ImGui::TextWrapped("%s", state->reason.c_str());
    }
}

/// The notes on the rows of @p agent whose values keep it from walking as it should.
void add_nav_agent_notes(rtti::context& ctx, const nav_agent_component& agent, row_notes& notes)
{
    const auto types = get_nav_project_settings(ctx).agent_types;
    if(agent.agent_type.index >= types.size())
    {
        notes.add("agent_type", {true, "The project has no agent type with this number any more: pick one."});
        return;
    }
    const nav_agent_type& type = types[agent.agent_type.index];
    if(agent.radius > type.radius + 1e-3f)
    {
        notes.add("radius",
                  {true,
                   fmt::format("The radius is larger than the {} agent type's {:.2g} m, which the mesh keeps from walls: "
                               "the agent brushes walls and cuts corners. Pick a larger agent type, or a radius of at "
                               "most {:.2g} m.",
                               type.name,
                               type.radius,
                               type.radius)});
    }
    const auto owner = agent.get_owner();
    if(agent.moved_by == nav_moved_by::character_controller && owner &&
       !owner.all_of<character_controller_component>())
    {
        notes.add("moved_by",
                  {true,
                   "The entity has no Character Controller: add one, or let the agent or a script move the entity."});
    }
    if(!ctx.has<nav_world>() || !owner)
    {
        return;
    }
    const auto& world = ctx.get_cached<nav_world>();
    if(!can_query_nav(world))
    {
        return;
    }
    if(world.get_navmesh(agent.agent_type.index) == nullptr)
    {
        notes.add("agent_type",
                  {true,
                   fmt::format("No navigation mesh is built for the {} agent type: add a Nav Mesh Volume for it and "
                               "build it.",
                               type.name)});
        return;
    }
    const auto* transform = owner.try_get<transform_component>();
    nav_query_filter filter;
    filter.agent_type = agent.agent_type.index;
    if(transform != nullptr &&
       !sample_nav_position(world, transform->get_position_global(), NAV_REACH_DISTANCE, filter).has_value())
    {
        notes.add("agent_type",
                  {true,
                   fmt::format("No navigation mesh of the {} agent type is within {:.0f} m of the entity: the agent "
                               "starts off the mesh and does not walk.",
                               type.name,
                               NAV_REACH_DISTANCE)});
    }
}
} // namespace

auto inspector_nav_agent_component::inspect(rtti::context& ctx,
                                            entt::meta_any& var,
                                            const meta_any_proxy& var_proxy,
                                            const var_info& info,
                                            const entt::meta_custom& custom) -> inspect_result
{
    const auto& agent = var.cast<const nav_agent_component&>();
    draw_nav_agent_state(ctx, agent);
    row_notes notes(var.base().data());
    add_nav_agent_notes(ctx, agent, notes);
    notes.draw_summary(var.type());
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

namespace
{
/// While the game plays, whether @p obstacle is cut out of the mesh or steered round, and why.
void draw_nav_obstacle_state(rtti::context& ctx, const nav_obstacle_component& obstacle, entt::handle owner)
{
    if(!ctx.has<play_mode>() || !ctx.get_cached<play_mode>().is_active() || !ctx.has<nav_system>() || !owner ||
       !owner.all_of<transform_component>())
    {
        return;
    }
    const auto& runtime = ctx.get_cached<nav_system>().get_runtime();
    if(!runtime.is_active())
    {
        return;
    }
    if(runtime.is_obstacle_carved(get_nav_obstacle_marks(owner).id))
    {
        ImGui::TextWrapped("%s Cut out of the mesh: paths go round it.", ICON_MDI_CHECK_CIRCLE);
        return;
    }
    const char* why = obstacle.carve_when_still
                          ? "it moves, has stood still for less than its Still Time, or its tiles are still building."
                          : "Carve When Still is off.";
    ImGui::TextWrapped("%s Steered round: %s", ICON_MDI_WALK, why);
}

/// The notes on the rows of @p obstacle whose values keep it from being cut out of the mesh.
void add_nav_obstacle_notes(const nav_obstacle_component& obstacle, entt::handle owner, row_notes& notes)
{
    if(!owner || !owner.all_of<transform_component>())
    {
        return;
    }
    const auto marks = get_nav_obstacle_marks(owner);
    std::vector<nav_source> colliders;
    if(obstacle.shape == nav_obstacle_shape::from_collider)
    {
        gather_nav_obstacle_colliders(owner, colliders);
    }
    if(obstacle.shape == nav_obstacle_shape::from_collider && colliders.empty())
    {
        notes.add("shape",
                  {false, "Neither the entity nor its children have a collider: a box of the obstacle's Center and "
                          "Size stands in."});
    }
    if(!obstacle.carve_when_still || !marks.bounds.is_populated())
    {
        return;
    }
    bool is_over_volume = false;
    bool is_over_updates = false;
    auto& registry = *owner.registry();
    for(const auto entity : registry.view<nav_mesh_volume_component, transform_component>())
    {
        const auto volume = get_nav_volume_info(entt::const_handle(registry, entity));
        const bool meets = volume.bounds.is_populated() && volume.bounds.min.x <= marks.bounds.max.x &&
                           volume.bounds.max.x >= marks.bounds.min.x && volume.bounds.min.z <= marks.bounds.max.z &&
                           volume.bounds.max.z >= marks.bounds.min.z;
        if(meets)
        {
            is_over_volume = true;
            is_over_updates = is_over_updates || volume.runtime_updates != nav_runtime_updates::off;
        }
    }
    if(!is_over_volume)
    {
        notes.add("carve_when_still",
                  {false, "It stands outside every Nav Mesh Volume: there is no mesh under it to cut, and agents only "
                          "steer round it."});
    }
    else if(!is_over_updates)
    {
        notes.add("carve_when_still",
                  {true,
                   "The Nav Mesh Volume under it has Runtime Updates set to Off, so it is never cut out: agents only "
                   "steer round it. Set the volume's Runtime Updates to Obstacles."});
    }
}
/// The note on @p field when the link's end at @p point does not join the mesh of an agent type that has tiles.
void add_nav_link_end_note(const nav_world& world, const math::vec3& point, const char* field, const char* name, row_notes& notes)
{
    const auto& types = world.get_agent_types();
    for(uint32_t type = 0; type < uint32_t(types.size()); ++type)
    {
        if(world.get_tiles(type).empty())
        {
            continue;
        }
        nav_query_filter filter;
        filter.agent_type = type;
        const auto hit = sample_nav_position(world, point, NAV_REACH_DISTANCE, filter);
        if(!hit)
        {
            notes.add(field,
                      {true,
                       fmt::format("{} is more than {:.0f} m from the {} mesh: agents of that type cannot use the link.",
                                   name,
                                   NAV_REACH_DISTANCE,
                                   types[type].name)});
            return;
        }
        const float across = math::length(math::vec2(hit->position.x - point.x, hit->position.z - point.z));
        const float up = std::abs(hit->position.y - point.y);
        if(across > types[type].radius || up > types[type].step_height)
        {
            notes.add(field,
                      {true,
                       fmt::format("{} is {:.1f} m from the {} mesh. A link joins the mesh within the agent type's "
                                   "radius of {:.2g} m across and its step of {:.2g} m up or down.",
                                   name,
                                   math::distance(hit->position, point),
                                   types[type].name,
                                   types[type].radius,
                                   types[type].step_height)});
            return;
        }
    }
}

/// The notes on the ends of @p link that do not reach the mesh.
void add_nav_link_notes(rtti::context& ctx, const nav_link_component& link, entt::handle owner, row_notes& notes)
{
    if(!owner || !owner.all_of<transform_component>() || !ctx.has<nav_world>())
    {
        return;
    }
    const auto& world = ctx.get_cached<nav_world>();
    if(!can_query_nav(world))
    {
        return;
    }
    const math::mat4 placed = owner.get<transform_component>().get_transform_global().get_matrix();
    add_nav_link_end_note(world, math::vec3(placed * math::vec4(link.start, 1.0f)), "start", "Start", notes);
    add_nav_link_end_note(world, math::vec3(placed * math::vec4(link.end, 1.0f)), "end", "End", notes);
}
} // namespace

auto inspector_nav_link_component::inspect(rtti::context& ctx,
                                           entt::meta_any& var,
                                           const meta_any_proxy& var_proxy,
                                           const var_info& info,
                                           const entt::meta_custom& custom) -> inspect_result
{
    auto& link = var.cast<nav_link_component&>();
    row_notes notes(var.base().data());
    add_nav_link_notes(ctx, link, link.get_owner(), notes);
    notes.draw_summary(var.type());
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_nav_obstacle_component::inspect(rtti::context& ctx,
                                               entt::meta_any& var,
                                               const meta_any_proxy& var_proxy,
                                               const var_info& info,
                                               const entt::meta_custom& custom) -> inspect_result
{
    auto& obstacle = var.cast<nav_obstacle_component&>();
    const entt::handle owner = obstacle.get_owner();
    draw_nav_obstacle_state(ctx, obstacle, owner);
    row_notes notes(var.base().data());
    add_nav_obstacle_notes(obstacle, owner, notes);
    notes.draw_summary(var.type());
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_nav_build_around_component::inspect(rtti::context& ctx,
                                                   entt::meta_any& var,
                                                   const meta_any_proxy& var_proxy,
                                                   const var_info& info,
                                                   const entt::meta_custom& custom) -> inspect_result
{
    auto& around = var.cast<nav_build_around_component&>();
    const entt::handle owner = around.get_owner();
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active() && ctx.has<nav_system>())
    {
        const auto& stats = ctx.get_cached<nav_system>().get_runtime().get_stats();
        if(stats.around_entities > 0)
        {
            ImGui::TextWrapped("%s %u tiles kept built round %u Nav Build Around %s.",
                               ICON_MDI_RADAR,
                               stats.around_tiles,
                               stats.around_entities,
                               stats.around_entities == 1 ? "entity" : "entities");
        }
    }
    row_notes notes(var.base().data());
    if(owner)
    {
        bool has_game_volume = false;
        auto& registry = *owner.registry();
        for(const auto entity : registry.view<nav_mesh_volume_component>())
        {
            has_game_volume = has_game_volume || registry.get<nav_mesh_volume_component>(entity).bake == nav_bake::in_game;
        }
        if(!has_game_volume)
        {
            notes.add("build_radius",
                      {false, "No Nav Mesh Volume in the scene is set to Bake In Game: there is nothing to build round "
                              "it. Volumes baked in the editor keep all their tiles."});
        }
    }
    if(around.drop_radius < around.build_radius)
    {
        notes.add("drop_radius",
                  {false, "It is less than the Build Radius, so it counts as the Build Radius: a tile at the edge is "
                          "built and dropped each time the entity steps back and forth."});
    }
    notes.draw_summary(var.type());
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

} // namespace unravel
