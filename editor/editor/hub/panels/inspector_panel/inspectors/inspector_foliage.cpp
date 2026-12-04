#include "inspector_foliage.h"
#include "inspectors.h"

#include <editor/foliage/foliage_brush.h>
#include <editor/imgui/integration/imgui_style.h>

#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/play_mode.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <string>

namespace unravel
{

namespace
{

/// The terrain layers the rules being drawn grow on: null while the inspected Foliage component has no terrain.
struct inspected_foliage_terrain
{
    bool is_set = false;
    const std::vector<terrain_layer>* layers = nullptr;
};
inspected_foliage_terrain g_inspected_foliage_terrain;


/// Whether @p data's store records a Generate.
auto has_generated_record(rtti::context& ctx, const foliage_component& data) -> bool
{
    const auto store = ctx.get_cached<foliage_system>().find_store(data.get_store());
    return store && store->get_generated_key() != 0;
}

/// Draws how many generated plants of @p data were erased or moved by hand, and the button that grows them again.
void draw_erased_plants(rtti::context& ctx, foliage_component& data, bool is_playing, bool is_generating)
{
    const auto store = ctx.get_cached<foliage_system>().find_store(data.get_store());
    const size_t erased = store ? store->get_erased_generated().size() : 0;
    if(erased == 0)
    {
        return;
    }
    const auto owner = data.get_owner();
    ImGui::TextWrapped("%zu generated plant(s) were erased or moved by hand. Generate leaves the erased ones out and the "
                       "moved ones where they were put.",
                       erased);
    ImGui::BeginDisabled(is_playing || is_generating);
    if(ImGui::Button("Restore Erased Plants", ImVec2(-1.0f, 0.0f)))
    {
        ctx.get_cached<foliage_brush_service>().generate_in_background(ctx, owner, true);
    }
    ImGui::EndDisabled();
    const char* tooltip = is_playing      ? "Placement rules generate in edit mode: stop play first."
                          : is_generating ? "The plants are being generated: this waits until they are in the store."
                                          : "Generates the rules again with the plants erased or moved by hand grown back "
                                            "where the rules place them. It is one undo step.";
    ImGui::SetItemTooltip("%s", tooltip);
}

/// What kind of plant plant @p id of @p data (on entity @p owner) is, as a sentence starts: painted, generated, or
/// generated and moved by hand.
auto get_plant_kind(rtti::context& ctx, entt::handle owner, const foliage_component& data, uint32_t id) -> const char*
{
    const auto flags = ctx.get_cached<foliage_brush_service>().get_plant_flags(owner, id);
    if((flags & foliage_flag_generated) == 0)
    {
        return "A painted plant";
    }
    const auto store = ctx.get_cached<foliage_system>().find_store(data.get_store());
    return store && store->is_erased_generated(id) ? "A generated plant, moved by hand," : "A generated plant";
}

/// Draws the plant of @p data selected in the Scene view in edit mode: what and where it is, and the buttons that
/// delete it and let it go.
void draw_selected_plant(rtti::context& ctx, foliage_component& data, bool is_playing)
{
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const auto owner = data.get_owner();
    const uint32_t id = is_playing ? 0u : brushes.get_selected_plant(owner);
    const auto plant = brushes.find_plant(owner, id);
    if(!plant)
    {
        return;
    }
    const char* how = brushes.is_tool_active ? "With Select in the Scene view's foliage panel, its gizmo moves, turns and "
                                               "scales it, and Delete removes it."
                                             : "The Scene view's gizmo moves, turns and scales it, and Delete removes it.";
    const auto message = fmt::format("{} of {} at ({:.2f}, {:.2f}, {:.2f}), scale {:.2f}, turned {:.0f} degrees. {}",
                                     get_plant_kind(ctx, owner, data, id),
                                     get_foliage_palette_name(data, plant->type),
                                     plant->position.x,
                                     plant->position.y,
                                     plant->position.z,
                                     plant->scale,
                                     math::degrees(plant->yaw),
                                     how);
    draw_inspector_banner("##foliage_selected_plant",
                          ICON_MDI_SPROUT,
                          ImGui::GetColorU32(ImGuiCol_CheckMark),
                          fmt::format("Plant {}", id),
                          message,
                          [&]()
                          {
                              if(ImGui::Button("Delete Plant"))
                              {
                                  brushes.erase_instances(ctx, owner, {id});
                                  brushes.select_plant(owner, 0);
                              }
                              ImGui::SetItemTooltip("%s",
                                                    "Removes the plant. A generated plant stays out of later Generates. "
                                                    "It is one undo step.");
                              ImGui::SameLine();
                              if(ImGui::Button("Deselect"))
                              {
                                  brushes.select_plant(owner, 0);
                              }
                          });
}

/// Draws the Generate button of @p data and the problem of its last Generate.
void draw_generate_button(rtti::context& ctx, foliage_component& data)
{
    const auto owner = data.get_owner();
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    const bool is_generating = brushes.is_generating(owner);
    ImGui::BeginDisabled(is_playing || is_generating);
    if(ImGui::Button(is_generating ? "Generating..." : "Generate", ImVec2(-1.0f, 0.0f)))
    {
        brushes.generate_in_background(ctx, owner, false);
    }
    ImGui::EndDisabled();
    const char* tooltip = is_playing      ? "Placement rules generate in edit mode: stop play first."
                          : is_generating ? "The plants grow on a worker thread, and appear in the store once they have grown."
                                          : "Places the plants of the Generated rules over the terrain, in place of the ones they "
                                            "placed before. Painted plants stay, generated plants erased by hand stay out, those "
                                            "moved by hand stay where they were put, and it is one undo step.";
    ImGui::SetItemTooltip("%s", tooltip);
    // Why the last Generate placed nothing, until a Generate runs again.
    if(const auto problem = brushes.get_generate_problem(owner); !problem.empty())
    {
        ImGui::TextWrapped("%s", problem.c_str());
    }
    if(foliage_brush_service::get_generated_state(owner, false) == foliage_generated_state::stale)
    {
        draw_inspector_banner("##foliage_generated_stale",
                              ICON_MDI_ALERT,
                              imgui_style::get_warning_color_u32(),
                              "Generated plants out of date",
                              "The rules, a type's placement settings, the terrain or where it lies changed since the last "
                              "Generate. Generate places the plants as they grow now.");
    }
    draw_erased_plants(ctx, data, is_playing, is_generating);
}
} // namespace

auto inspector_foliage_component::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<foliage_component&>();
    draw_selected_plant(ctx, data, ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active());
    // Generate is offered while the rules grow plants into the store, and while it holds plants a Generate placed.
    if(data.has_placement_rules(foliage_placement_mode::generated) || has_generated_record(ctx, data))
    {
        draw_generate_button(ctx, data);
    }
    // The rules' rows ask about this terrain while they are drawn.
    const auto* terrain = find_foliage_terrain(data);
    const inspected_context_scope<inspected_foliage_terrain> scope(g_inspected_foliage_terrain,
                                                                   {true, terrain != nullptr ? &terrain->get_layers() : nullptr});
    row_notes notes(var.base().data());
    if(!(ctx.get_cached<foliage_system>().get_interaction_recovery() > 0.0f) && lays_foliage_plants_over(data))
    {
        notes.add("bodies_bend_plants", {true, "No plant lays over while the project's Interaction Recovery is 0."});
    }
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_foliage_placement_rule::inspect(rtti::context& ctx,
                                               entt::meta_any& var,
                                               const meta_any_proxy& var_proxy,
                                               const var_info& info,
                                               const entt::meta_custom& custom) -> inspect_result
{
    const auto& rule = var.cast<const foliage_placement_rule&>();
    row_notes notes(var.base().data());
    if(!rule.type)
    {
        notes.add("type", {true, "Without a Foliage Type the rule places nothing."});
    }
    const auto& inspected = g_inspected_foliage_terrain;
    if(inspected.is_set && inspected.layers == nullptr)
    {
        notes.add("layer", {true, "This entity and its parents have no Terrain, so the rule places nothing. Add the Foliage component to a terrain or to a child of one."});
    }
    else if(inspected.layers != nullptr && rule.every_layer)
    {
        notes.add("layer", {false, "Every Layer is on: it grows on the whole terrain."});
    }
    else if(inspected.layers != nullptr && rule.layer >= inspected.layers->size())
    {
        notes.add("layer",
                  {true,
                   fmt::format("The terrain has {} layers, counted from 0, and none is layer {}, so the rule places nothing.",
                               inspected.layers->size(),
                               rule.layer)});
    }
    else if(inspected.layers != nullptr)
    {
        const auto& name = (*inspected.layers)[rule.layer].name;
        notes.add("layer", {false, name.empty() ? std::string("It grows on an unnamed layer.") : fmt::format("It grows on {}.", name)});
    }
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

} // namespace unravel
