#include "foliage_tool.h"
#include "brush_view.h"

#include <editor/editing/editing_manager.h>
#include <editor/foliage/foliage_brush.h>
#include <editor/shortcuts.h>

#include <engine/engine.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_type.h>
#include <engine/play_mode.h>
#include <engine/rendering/camera.h>

#include <filesystem/filesystem.h>

#include <algorithm>
#include <string>

namespace unravel
{

namespace
{
constexpr float FOLIAGE_TOOL_MIN_RADIUS = 0.5f;
constexpr float FOLIAGE_TOOL_MAX_RADIUS = 200.0f;

/// The name the palette gives entry @p index of @p foliage: its type's file name.
auto get_foliage_type_name(const foliage_component& foliage, size_t index) -> std::string
{
    const auto& types = foliage.get_types();
    if(index >= types.size() || !types[index])
    {
        return "Type " + std::to_string(index);
    }
    return fs::path(types[index].id()).stem().string();
}

auto get_foliage_hint(const foliage_brush_settings& brush) -> const char*
{
    return brush.mode == foliage_brush_mode::erase ? "Drag over plants to remove them." : "Drag on the ground to paint the chosen types. Shift erases them.";
}
} // namespace

auto foliage_tool::find_foliage(editing_manager& em) -> entt::handle
{
    return brush_view::find_selected<foliage_component>(em);
}

auto foliage_tool::update(rtti::context& ctx, editing_manager& em, const camera& camera, const ImRect& image) -> bool
{
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    // A store whose file was read back stale since the last stroke takes the newest content back before it is drawn.
    brushes.check_reloads();
    const auto foliage = find_foliage(em);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    if(!foliage || !brushes.is_tool_active || is_playing)
    {
        if(is_stroking_)
        {
            brushes.end_stroke(ctx);
            is_stroking_ = false;
        }
        return false;
    }
    if(ImGui::IsItemHovered())
    {
        brush_view::resize_with_keys(brushes.settings.radius, FOLIAGE_TOOL_MIN_RADIUS, FOLIAGE_TOOL_MAX_RADIUS);
    }
    auto& registry = *foliage.registry();
    hpp::optional<math::vec3> point;
    math::vec3 start;
    math::vec3 direction;
    if(ImGui::IsItemHovered() && brush_view::get_mouse_ray(camera, image, start, direction))
    {
        point = brush_view::raycast_terrains(registry, start, direction);
    }
    const bool is_hovered = point.has_value();
    const bool starts = is_hovered && ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() &&
                        !ImGui::IsKeyDown(shortcuts::modifier_camera_orbit);
    if(starts)
    {
        is_stroking_ = true;
    }
    if(is_stroking_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        brushes.end_stroke(ctx);
        is_stroking_ = false;
    }
    if(is_stroking_ && is_hovered)
    {
        auto brush = brushes.settings;
        brush.invert = ImGui::GetIO().KeyShift;
        brushes.apply(ctx, foliage, brush, *point);
    }
    if(is_hovered)
    {
        const bool erases = brushes.settings.mode == foliage_brush_mode::erase || ImGui::GetIO().KeyShift;
        const ImU32 color = erases ? IM_COL32(255, 140, 110, 230) : IM_COL32(130, 230, 120, 230);
        brush_view::draw_ring(
            camera,
            image,
            [&registry](const math::vec3& around) -> hpp::optional<float>
            {
                math::vec3 ground;
                math::vec3 normal;
                return foliage_brush_service::find_ground(registry, around, ground, normal) ? hpp::optional<float>(ground.y)
                                                                                           : hpp::optional<float>();
            },
            *point,
            brushes.settings.radius,
            color);
    }
    return is_hovered || is_stroking_;
}

void foliage_tool::draw_palette(entt::handle foliage, foliage_brush_service& brushes)
{
    const auto& component = foliage.get<foliage_component>();
    const auto& types = component.get_types();
    if(types.empty())
    {
        ImGui::TextWrapped("The Foliage component has no types yet. Add Foliage Types under Types in the Inspector to paint them.");
        return;
    }
    auto& chosen = brushes.settings.types;
    for(size_t index = 0; index < types.size(); ++index)
    {
        ImGui::PushID(int(index));
        const auto entry = uint16_t(index);
        bool is_chosen = std::find(chosen.begin(), chosen.end(), entry) != chosen.end();
        if(ImGui::Checkbox(get_foliage_type_name(component, index).c_str(), &is_chosen))
        {
            if(is_chosen)
            {
                chosen.push_back(entry);
            }
            else
            {
                chosen.erase(std::remove(chosen.begin(), chosen.end(), entry), chosen.end());
            }
        }
        ImGui::SetItemTooltip("%s", "Paint this type with the brush. Several chosen types are painted together, each at its own density.");
        ImGui::PopID();
    }
}

auto foliage_tool::get_stats(rtti::context& ctx, entt::handle foliage) -> const foliage_component_stats&
{
    const auto& component = foliage.get<foliage_component>();
    const auto store = ctx.get_cached<foliage_system>().find_store(component.get_store());
    const uint64_t revision = store ? store->get_revision() : 0;
    const bool is_stale = store.get() != stats_store_ || revision != stats_revision_ || component.get_types().size() != stats_types_;
    if(is_stale)
    {
        stats_ = foliage_brush_service::get_stats(ctx, foliage);
        stats_store_ = store.get();
        stats_revision_ = revision;
        stats_types_ = component.get_types().size();
    }
    return stats_;
}

void foliage_tool::draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& view)
{
    const auto foliage = find_foliage(em);
    if(!foliage)
    {
        return;
    }
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    auto& brush = brushes.settings;
    const float font = ImGui::GetFontSize();
    const float width = font * 22.0f;
    ImGui::SetCursorScreenPos(ImVec2(view.Min.x + font * 0.5f, view.Min.y + font * 2.5f));
    if(!ImGui::BeginChild("##foliage_tool", ImVec2(width, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar))
    {
        ImGui::EndChild();
        return;
    }
    ImGui::TextUnformatted("Foliage");
    if(ImGui::RadioButton("Select", !brushes.is_tool_active))
    {
        brushes.is_tool_active = false;
    }
    ImGui::SetItemTooltip("%s", "Clicks in the view select, as they do without the foliage tool.");
    ImGui::SameLine();
    if(ImGui::RadioButton("Paint", brushes.is_tool_active && brush.mode == foliage_brush_mode::paint))
    {
        brushes.is_tool_active = true;
        brush.mode = foliage_brush_mode::paint;
    }
    ImGui::SetItemTooltip("%s", "Places plants of the chosen types on the ground under the brush, up to their density and keeping their spacing. Hold Shift to erase them.");
    ImGui::SameLine();
    if(ImGui::RadioButton("Erase", brushes.is_tool_active && brush.mode == foliage_brush_mode::erase))
    {
        brushes.is_tool_active = true;
        brush.mode = foliage_brush_mode::erase;
    }
    ImGui::SetItemTooltip("%s", "Removes the plants under the brush.");
    if(brushes.is_tool_active)
    {
        ImGui::Separator();
        const float label_width = font * 5.5f;
        ImGui::SetNextItemWidth(-label_width);
        ImGui::SliderFloat("Radius", &brush.radius, FOLIAGE_TOOL_MIN_RADIUS, FOLIAGE_TOOL_MAX_RADIUS, "%.1f m", ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("%s", "The brush's radius, in metres. [ and ] make it smaller and larger.");
        if(brush.mode == foliage_brush_mode::paint)
        {
            ImGui::SetNextItemWidth(-label_width);
            ImGui::SliderFloat("Density", &brush.density, 0.0f, 2.0f, "%.2f");
            ImGui::SetItemTooltip("%s", "The share of each type's Density the brush paints to: 1 paints each type at its own Density.");
        }
        else
        {
            ImGui::Checkbox("Chosen Types Only", &brush.erase_chosen_only);
            ImGui::SetItemTooltip("%s", "Removes only the types chosen in the palette; otherwise every type.");
        }
        draw_palette(foliage, brushes);
        ImGui::TextDisabled("%s", get_foliage_hint(brush));
    }
    ImGui::Separator();
    const auto& stats = get_stats(ctx, foliage);
    ImGui::Text("%zu instances in %zu cells", stats.instances, stats.used_cells);
    ImGui::EndChild();
}

} // namespace unravel
