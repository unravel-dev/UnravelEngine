#include "foliage_tool.h"
#include "brush_view.h"

#include <editor/editing/editing_manager.h>
#include <editor/foliage/foliage_brush.h>
#include <editor/shortcuts.h>

#include <engine/engine.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_query.h>
#include <engine/play_mode.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/mesh.h>

#include <logging/logging.h>

#include <algorithm>
#include <array>

namespace unravel
{

namespace
{
constexpr float FOLIAGE_TOOL_MIN_RADIUS = 0.5f;
constexpr float FOLIAGE_TOOL_MAX_RADIUS = 200.0f;
/// The outline of the selected plant.
constexpr ImU32 FOLIAGE_SELECTED_PLANT_COLOR = IM_COL32(255, 200, 60, 230);

/// Whether the gizmo moved, turned or scaled a plant from @p before to @p after by more than the float noise of a press
/// that does not drag: a millimetre of travel, or a millionth of the plant's distance from the origin where float
/// steps grow past that, or a ten-thousandth of the plant's size along its axes.
auto is_plant_matrix_changed(const math::mat4& before, const math::mat4& after) -> bool
{
    const float size = std::max(math::length(math::vec3(before[0])), 1e-3f);
    for(int axis = 0; axis < 3; ++axis)
    {
        if(math::length(math::vec3(after[axis] - before[axis])) > 1e-4f * size)
        {
            return true;
        }
    }
    const float travel = std::max(1e-3f, math::length(math::vec3(before[3])) * 1e-6f);
    return math::length(math::vec3(after[3] - before[3])) > travel;
}

/// @p dragged, which a scale gizmo made from @p start, scaled as a whole: by the axis whose length changed most, as the
/// uniform gizmo's axis handles scale one axis alone.
auto make_uniform_scale(const math::mat4& start, const math::mat4& dragged) -> math::mat4
{
    float ratio = 1.0f;
    for(int axis = 0; axis < 3; ++axis)
    {
        const float before = math::length(math::vec3(start[axis]));
        const float now = before > 0.0f ? math::length(math::vec3(dragged[axis])) / before : 1.0f;
        ratio = std::abs(now - 1.0f) > std::abs(ratio - 1.0f) ? now : ratio;
    }
    math::mat4 uniform = start;
    for(int axis = 0; axis < 3; ++axis)
    {
        uniform[axis] = start[axis] * ratio;
    }
    return uniform;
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

auto foliage_tool::update(rtti::context& ctx, editing_manager& em, const camera_component& view, const ImRect& image, bool is_mouse_taken)
    -> bool
{
    const auto& camera = view.get_camera();
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    // A store whose file was read back stale since the last stroke takes the newest content back before it is drawn.
    brushes.check_reloads();
    const auto foliage = find_foliage(em);
    // Another entity selected lets go the plant selected in the one shown before.
    if(foliage != shown_foliage_)
    {
        // A drag of the plant of the entity shown before ends here: the view draws no gizmo for it any more.
        end_plant_drag(ctx);
        if(shown_foliage_)
        {
            brushes.select_plant(shown_foliage_, 0);
        }
        shown_foliage_ = foliage;
    }
    brushes.let_go_missing_plant(foliage);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    if(!foliage || !brushes.is_tool_active || is_playing)
    {
        if(is_stroking_)
        {
            brushes.end_stroke(ctx);
            is_stroking_ = false;
        }
        // Select: a click picks a plant of the selected Foliage component, or selects as without the tool. A press
        // that picked one keeps the mouse until it is let go, so the view's box selection does not start from it.
        if(foliage && !is_playing)
        {
            draw_selected_plant(ctx, foliage, view, image);
            const bool picks = !is_mouse_taken && pick_plant(ctx, em, foliage, view, image);
            is_holding_pick_ = picks || (is_holding_pick_ && ImGui::IsMouseDown(ImGuiMouseButton_Left));
            return is_holding_pick_;
        }
        is_holding_pick_ = false;
        return false;
    }
    is_holding_pick_ = false;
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

auto foliage_tool::pick_plant(rtti::context& ctx, editing_manager& em, entt::handle foliage, const camera_component& view, const ImRect& image)
    -> bool
{
    const auto& camera = view.get_camera();
    const bool is_click = ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() &&
                          !ImGui::IsKeyDown(shortcuts::modifier_camera_orbit);
    math::vec3 start;
    math::vec3 direction;
    if(!is_click || !brush_view::get_mouse_ray(camera, image, start, direction))
    {
        return false;
    }
    auto* scn = em.get_active_scene(ctx);
    const auto hit = scn != nullptr ? foliage_brush_service::pick_visible_plant(ctx, *scn, foliage, scene_ray{start, direction}, view)
                                    : hpp::nullopt;
    ctx.get_cached<foliage_brush_service>().select_plant(foliage, hit ? hit->id : 0);
    return hit.has_value();
}

void foliage_tool::draw_selected_plant(rtti::context& ctx, entt::handle foliage, const camera_component& view, const ImRect& image)
{
    const auto& camera = view.get_camera();
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const uint32_t id = brushes.get_selected_plant(foliage);
    const auto plant = brushes.find_plant(foliage, id);
    // The box where the plant is drawn: in an unevenly scaled component it leans with the component, as the plant does.
    const auto drawn = brushes.find_plant_matrix(ctx, foliage, id, view);
    if(!plant || !drawn)
    {
        return;
    }
    const auto shape = get_foliage_palette_mesh(foliage.get<foliage_component>(), plant->type);
    if(!shape || !shape->get_bounds().is_populated())
    {
        return;
    }
    const auto& bounds = shape->get_bounds();
    const math::mat4& matrix = *drawn;
    std::array<ImVec2, 8> corners;
    std::array<bool, 8> in_front{};
    for(size_t corner = 0; corner < corners.size(); ++corner)
    {
        const math::vec3 local((corner & 1u) != 0 ? bounds.max.x : bounds.min.x,
                               (corner & 2u) != 0 ? bounds.max.y : bounds.min.y,
                               (corner & 4u) != 0 ? bounds.max.z : bounds.min.z);
        const math::vec3 world = math::vec3(matrix * math::vec4(local, 1.0f));
        // A corner behind the camera has no place in the view: its edges are not drawn, the others are.
        in_front[corner] = math::dot(world - camera.get_position(), camera.z_unit_axis()) > camera.get_near_clip();
        if(in_front[corner])
        {
            corners[corner] = brush_view::viewport_to_image(camera, image, camera.world_to_viewport(world));
        }
    }
    constexpr std::array<std::pair<int, int>, 12> edges = {{{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}}};
    auto* draw_list = ImGui::GetWindowDrawList();
    draw_list->PushClipRect(image.Min, image.Max, true);
    for(const auto& [from, to] : edges)
    {
        if(in_front[size_t(from)] && in_front[size_t(to)])
        {
            draw_list->AddLine(corners[size_t(from)], corners[size_t(to)], FOLIAGE_SELECTED_PLANT_COLOR, 1.5f);
        }
    }
    draw_list->PopClipRect();
}

auto foliage_tool::manipulate_plant(rtti::context& ctx, editing_manager& em, const camera& camera, const float* snap) -> bool
{
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const auto foliage = find_foliage(em);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    // While playing, and while a brush paints or erases, the entity keeps its own gizmo: plants are edited in edit mode
    // with Select.
    const uint32_t id = foliage && !is_playing && !brushes.is_tool_active ? brushes.get_selected_plant(foliage) : 0;
    const auto plant = brushes.find_plant(foliage, id);
    if(!plant)
    {
        // A plant that went away while its gizmo was dragged (Delete, an undo) ends the drag here, this frame: the
        // entity's gizmo, which the view draws once no plant is selected, does not carry it on.
        const bool was_dragging = is_dragging_plant_ && ImGuizmo::IsUsing();
        end_plant_drag(ctx);
        return was_dragging;
    }
    // Plants scale as a whole: the scale gizmo is the uniform one, whose axis handles scale the whole plant too.
    const auto operation = em.operation == ImGuizmo::SCALE    ? ImGuizmo::SCALEU
                           : em.operation == ImGuizmo::ROTATE ? ImGuizmo::ROTATE
                                                              : ImGuizmo::TRANSLATE;
    // A drag turns the tool's own matrix from the press to the release: the store rounds a plant's turn, which would
    // swallow the small turn of each frame of a slow drag.
    if(!ImGuizmo::IsUsing())
    {
        gizmo_plant_ = id;
        gizmo_matrix_ = get_foliage_plant_matrix(*plant);
        applied_matrix_ = gizmo_matrix_;
        drag_start_matrix_ = gizmo_matrix_;
        is_move_refusal_told_ = false;
    }
    // The press that picked the plant is not a press on the gizmo that appears under it.
    ImGuizmo::Enable(!is_holding_pick_);
    ImGuizmo::Manipulate(camera.get_view(),
                         camera.get_projection_unjittered(),
                         operation,
                         em.mode,
                         math::value_ptr(gizmo_matrix_),
                         nullptr,
                         snap);
    is_dragging_plant_ = ImGuizmo::IsUsing();
    if(is_dragging_plant_ && operation == ImGuizmo::SCALEU)
    {
        gizmo_matrix_ = make_uniform_scale(drag_start_matrix_, gizmo_matrix_);
    }
    if(is_dragging_plant_)
    {
        // The edit opens with the first real change, and a move waits for one: a press that does not drag leaves the
        // plant as it is and adds no undo step.
        const bool is_changed = gizmo_plant_ == id && is_plant_matrix_changed(applied_matrix_, gizmo_matrix_);
        // An edit something else closed meanwhile (an MCP stroke ends the open one) opens again.
        if(is_changed && (!is_moving_plant_ || !brushes.is_editing_plants(foliage)))
        {
            is_moving_plant_ = brushes.begin_plant_edit(ctx, foliage);
        }
        std::string refused;
        if(is_changed && is_moving_plant_)
        {
            if(brushes.move_plant(ctx, foliage, id, make_foliage_world_instance(gizmo_matrix_, plant->type), &refused))
            {
                applied_matrix_ = gizmo_matrix_;
            }
            else if(!is_move_refusal_told_)
            {
                // The plant stays where the store kept it; the gizmo snaps back to it on release.
                APPLOG_WARNING("The plant was not moved there. {}", refused);
                is_move_refusal_told_ = true;
            }
        }
    }
    else if(is_moving_plant_)
    {
        brushes.end_stroke(ctx);
        is_moving_plant_ = false;
    }
    return true;
}

void foliage_tool::end_plant_drag(rtti::context& ctx)
{
    if(is_moving_plant_)
    {
        ctx.get_cached<foliage_brush_service>().end_stroke(ctx);
        is_moving_plant_ = false;
    }
    if(is_dragging_plant_ && ImGuizmo::IsUsing())
    {
        ImGuizmo::Enable(false);
    }
    is_dragging_plant_ = false;
}

auto foliage_tool::delete_selected_plant(rtti::context& ctx, editing_manager& em) -> bool
{
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const auto foliage = find_foliage(em);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    // A plant selected in edit mode with Select takes the key, also while its store loads again: the entity is not
    // what the press meant.
    if(!foliage || is_playing || brushes.is_tool_active || !brushes.holds_plant_selection(foliage))
    {
        return false;
    }
    const uint32_t id = brushes.get_selected_plant(foliage);
    if(id == 0)
    {
        return true;
    }
    brushes.erase_instances(ctx, foliage, {id});
    brushes.select_plant(foliage, 0);
    return true;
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
        if(ImGui::Checkbox(get_foliage_palette_name(component, index).c_str(), &is_chosen))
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
    ImGui::SetItemTooltip("%s",
                          "A click on one of the component's plants selects that plant: the gizmo moves, turns and scales it, and "
                          "Delete removes it. Other clicks select as they do without the foliage tool.");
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
