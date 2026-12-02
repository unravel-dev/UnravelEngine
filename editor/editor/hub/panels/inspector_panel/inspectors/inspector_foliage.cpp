#include "inspector_foliage.h"
#include "inspectors.h"

#include <editor/foliage/foliage_brush.h>
#include <editor/imgui/integration/imgui_style.h>

#include <engine/ecs/components/id_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/play_mode.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <string>

namespace unravel
{

namespace
{
/// Why the last Generate placed nothing, and the entity it ran on: shown under that entity's button until a Generate
/// runs again.
struct generate_problem
{
    hpp::uuid entity;
    std::string text;
};
generate_problem last_generate_problem;

/// The id of @p entity; nil without one.
auto get_entity_id(entt::const_handle entity) -> hpp::uuid
{
    const auto* id = entity ? entity.try_get<id_component>() : nullptr;
    return id != nullptr ? id->id : hpp::uuid{};
}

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

/// Draws how many generated plants of @p data were erased by hand, and the button that grows them again.
void draw_erased_plants(rtti::context& ctx, foliage_component& data, bool is_playing)
{
    const auto store = ctx.get_cached<foliage_system>().find_store(data.get_store());
    const size_t erased = store ? store->get_erased_generated().size() : 0;
    if(erased == 0)
    {
        return;
    }
    const auto owner = data.get_owner();
    ImGui::TextWrapped("%zu generated plant(s) were erased by hand. Generate leaves them out whenever the rules grow "
                       "them.",
                       erased);
    ImGui::BeginDisabled(is_playing);
    if(ImGui::Button("Restore Erased Plants", ImVec2(-1.0f, 0.0f)))
    {
        std::string problem;
        ctx.get_cached<foliage_brush_service>().restore_erased(ctx, owner, &problem);
        last_generate_problem = {get_entity_id(owner), std::move(problem)};
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s",
                          is_playing ? "Placement rules generate in edit mode: stop play first."
                                     : "Generates the rules again with the plants erased by hand grown back. It is one "
                                       "undo step.");
}

/// Draws the Generate button of @p data and the problem of its last Generate.
void draw_generate_button(rtti::context& ctx, foliage_component& data)
{
    const auto owner = data.get_owner();
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    ImGui::BeginDisabled(is_playing);
    if(ImGui::Button("Generate", ImVec2(-1.0f, 0.0f)))
    {
        std::string problem;
        ctx.get_cached<foliage_brush_service>().generate(ctx, owner, &problem);
        last_generate_problem = {get_entity_id(owner), std::move(problem)};
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s",
                          is_playing ? "Placement rules generate in edit mode: stop play first."
                                     : "Places the plants of the Generated rules over the terrain, in place of the ones they placed before. "
                                       "Painted plants stay, generated plants erased by hand stay out, and it is one "
                                       "undo step.");
    if(!last_generate_problem.text.empty() && last_generate_problem.entity == get_entity_id(owner))
    {
        ImGui::TextWrapped("%s", last_generate_problem.text.c_str());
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
    draw_erased_plants(ctx, data, is_playing);
}
} // namespace

auto inspector_foliage_component::inspect(rtti::context& ctx,
                                          entt::meta_any& var,
                                          const meta_any_proxy& var_proxy,
                                          const var_info& info,
                                          const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<foliage_component&>();
    // Generate is offered while the rules grow plants into the store, and while it holds plants a Generate placed.
    if(data.has_placement_rules(foliage_placement_mode::generated) || has_generated_record(ctx, data))
    {
        draw_generate_button(ctx, data);
    }
    // The rules' rows ask about this terrain while they are drawn.
    const auto* terrain = find_foliage_terrain(data);
    const inspected_context_scope<inspected_foliage_terrain> scope(g_inspected_foliage_terrain,
                                                                   {true, terrain != nullptr ? &terrain->get_layers() : nullptr});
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
