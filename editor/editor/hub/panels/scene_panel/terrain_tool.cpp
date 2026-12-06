#include "terrain_tool.h"
#include "brush_view.h"

#include <editor/editing/editing_manager.h>
#include <editor/hub/panels/content_browser_panel/content_browser_item.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/shortcuts.h>
#include <editor/terrain/terrain_brush.h>

#include <engine/assets/impl/asset_reader.h>
#include <engine/engine.h>
#include <engine/play_mode.h>
#include <engine/rendering/camera.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <filedialog/filedialog.h>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace unravel
{

namespace
{
constexpr float MIN_RADIUS = 0.5f;
constexpr float MAX_RADIUS = 200.0f;
/// The card's title.
constexpr const char* TERRAIN_PANEL_TITLE = "Terrain";
/// The sculpt brushes' rows under Sculpt.
constexpr size_t SCULPT_MODES_PER_ROW = 4;

struct brush_mode_button
{
    terrain_brush_mode mode;
    const char* label;
    const char* tooltip;
};

constexpr std::array<brush_mode_button, 8> SCULPT_MODES = {{
    {terrain_brush_mode::raise, "Raise", "Raises the ground under the brush while the left button is held. Hold Shift to lower it."},
    {terrain_brush_mode::lower, "Lower", "Lowers the ground under the brush while the left button is held. Hold Shift to raise it."},
    {terrain_brush_mode::smooth, "Smooth", "Evens out the bumps under the brush."},
    {terrain_brush_mode::flatten, "Flatten", "Brings the ground under the brush to the height where the stroke started. With a Terrace Step, steps it into terraces instead."},
    {terrain_brush_mode::erode, "Erode", "Lets ground steeper than the Talus Angle slide down until it rests at it, as loose rock and soil do."},
    {terrain_brush_mode::ramp, "Ramp", "Lays a straight slope from where the stroke starts to where it ends: press on the ground, drag and let go."},
    {terrain_brush_mode::noise, "Noise", "Roughens the ground with bumps fixed to the terrain. Hold Shift to push them the other way."},
    {terrain_brush_mode::hole, "Hole", "Cuts holes in the ground for a cave mouth that a mesh fills. Hold Shift to fill them again. Bullet physics does not cut holes."},
}};

static_assert(SCULPT_MODES.size() % SCULPT_MODES_PER_ROW == 0, "the sculpt brushes fill whole rows");

/// What a stroke of @p brush does, as the panel's hint says it.
auto get_mode_hint(const terrain_brush_settings& brush) -> const char*
{
    switch(brush.mode)
    {
        case terrain_brush_mode::raise:
            return "Drag on the terrain to raise it. Shift lowers it.";
        case terrain_brush_mode::lower:
            return "Drag on the terrain to lower it. Shift raises it.";
        case terrain_brush_mode::smooth:
            return "Drag over bumps to even them out.";
        case terrain_brush_mode::flatten:
            return brush.terrace_step > 0.0f ? "Drag to step the ground into terraces." : "Drag to level the ground at the height you start on.";
        case terrain_brush_mode::erode:
            return "Drag over steep ground to let it settle.";
        case terrain_brush_mode::ramp:
            return "Press where the ramp starts and drag to where it ends.";
        case terrain_brush_mode::noise:
            return "Drag to roughen the ground.";
        case terrain_brush_mode::hole:
            return "Drag to cut holes. Shift fills them.";
        case terrain_brush_mode::paint:
        default:
            return "Drag to paint the chosen layer. Shift takes it away.";
    }
}

/// Whether @p texture has its compiled file: a swatch loads it then, and not before, when it would load the source.
auto has_compiled_file(const asset_handle<gfx::texture>& texture) -> bool
{
    if(texture.is_ready())
    {
        return true;
    }
    fs::error_code ec;
    return fs::exists(asset_reader::resolve_compiled_path(texture.id()), ec);
}

/// The name the palette and the combo give layer @p index of @p layers.
auto get_layer_name(const std::vector<terrain_layer>& layers, uint32_t index) -> std::string
{
    return index < layers.size() && !layers[index].name.empty() ? layers[index].name : "Layer " + std::to_string(index);
}

/// The layer of @p terrain that @p brush paints: the chosen one, or the terrain's last when it has fewer. The brush's
/// settings outlive the terrain they were chosen on and its layers can be removed, so the choice itself stays for the
/// terrains that have it.
auto get_paint_layer(entt::handle terrain, const terrain_brush_settings& brush) -> uint32_t
{
    const auto& layers = terrain.get<terrain_component>().get_layers();
    return layers.empty() ? brush.layer : std::min(brush.layer, uint32_t(layers.size() - 1));
}

/// Asks where to write the heights of @p terrain and writes them there.
void export_heights(const terrain_component& terrain)
{
    const auto& data = terrain.get_data();
    if(!data)
    {
        APPLOG_WARNING("The terrain has no bake yet, so there are no heights to export.");
        return;
    }
    std::string picked;
    if(!native::save_file_dialog(picked, {"*.exr"}, "OpenEXR images", "Export the terrain's heights", fs::resolve_protocol("app:/data").string()))
    {
        return;
    }
    fs::path path(picked);
    if(path.extension() != ".exr")
    {
        path += ".exr";
    }
    if(export_terrain_heights(*data, path))
    {
        APPLOG_INFO("The terrain's heights were written to {}.", path.generic_string());
    }
}
} // namespace

auto terrain_tool::find_terrain(editing_manager& em) -> entt::handle
{
    return brush_view::find_selected<terrain_component>(em);
}

auto terrain_tool::find_point(const camera& camera, const viewport_image& image, entt::handle terrain, math::vec3& point) const -> bool
{
    math::vec3 start;
    math::vec3 direction;
    if(!brush_view::get_mouse_ray(camera, image, start, direction))
    {
        return false;
    }
    const auto hit = brush_view::raycast_terrain(terrain.get<terrain_component>(), start, direction);
    if(!hit)
    {
        return false;
    }
    point = *hit;
    return true;
}

void terrain_tool::draw_ring(const camera& camera, const viewport_image& image, entt::handle terrain, const math::vec3& point) const
{
    const auto& brushes = engine::context().get_cached<terrain_brush_service>();
    const auto& brush = brushes.settings;
    const auto& component = terrain.get<terrain_component>();
    auto* draw_list = ImGui::GetWindowDrawList();
    const bool turns_around = brush.mode == terrain_brush_mode::raise || brush.mode == terrain_brush_mode::lower ||
                              brush.mode == terrain_brush_mode::noise || brush.mode == terrain_brush_mode::hole;
    const bool is_inverted = ImGui::GetIO().KeyShift && turns_around;
    const ImU32 color = brush.mode == terrain_brush_mode::paint ? IM_COL32(120, 200, 255, 230)
                        : is_inverted                           ? IM_COL32(255, 140, 110, 230)
                                                                : IM_COL32(255, 220, 120, 230);
    brush_view::draw_ring(
        camera,
        image,
        [&component](const math::vec3& around)
        {
            return component.sample_height(around);
        },
        point,
        brush.radius,
        color);
    // A ramp under way shows the line it lays.
    const auto start = brushes.get_ramp_start();
    if(!start)
    {
        return;
    }
    const auto start_on_window = image.world_to_window(camera, *start);
    const auto centre = image.world_to_window(camera, point);
    if(start_on_window && centre)
    {
        draw_list->AddLine(*start_on_window, *centre, color, 2.0f);
    }
}

auto terrain_tool::update(rtti::context& ctx, editing_manager& em, const camera& camera, const viewport_image& image) -> bool
{
    auto& brushes = ctx.get_cached<terrain_brush_service>();
    const auto terrain = find_terrain(em);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    if(!terrain || !brushes.is_tool_active || is_playing)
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
        resize_with_keys(brushes.settings);
    }
    math::vec3 point;
    const bool is_hovered = ImGui::IsItemHovered() && find_point(camera, image, terrain, point);
    // A stroke starts with a left click on the ground, not on the gizmo or with the orbit key, and goes on while the
    // button is held.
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
        brush.layer = get_paint_layer(terrain, brush);
        brushes.apply(ctx, terrain, brush, point, ImGui::GetIO().DeltaTime);
    }
    if(is_hovered)
    {
        draw_ring(camera, image, terrain, point);
    }
    return is_hovered || is_stroking_;
}

void terrain_tool::resize_with_keys(terrain_brush_settings& brush)
{
    brush_view::resize_with_keys(brush.radius, MIN_RADIUS, MAX_RADIUS);
}

void terrain_tool::draw_modes(terrain_brush_service& brushes)
{
    auto& brush = brushes.settings;
    const bool is_painting = brushes.is_tool_active && brush.mode == terrain_brush_mode::paint;
    const bool is_sculpting = brushes.is_tool_active && !is_painting;
    if(is_sculpting)
    {
        sculpt_mode_ = brush.mode;
    }
    const std::array<brush_view::segment, 3> modes = {{
        {ICON_MDI_CURSOR_DEFAULT " Select",
         "Clicks in the view select, as they do without the terrain tool.",
         !brushes.is_tool_active},
        {ICON_MDI_IMAGE_FILTER_HDR " Sculpt",
         "Shapes the ground under the brush with the sculpt brush chosen below.",
         is_sculpting},
        {ICON_MDI_BRUSH " Paint", "Paints the chosen layer under the brush. Hold Shift to take it away.", is_painting},
    }};
    if(const auto pressed =
           brush_view::draw_segments("##terrain_modes", modes.data(), modes.size(), brush_view::get_mode_height()))
    {
        brushes.is_tool_active = *pressed != 0;
        if(*pressed == 1)
        {
            brush.mode = sculpt_mode_;
        }
        else if(*pressed == 2)
        {
            brush.mode = terrain_brush_mode::paint;
        }
    }
    if(!brushes.is_tool_active || brush.mode == terrain_brush_mode::paint)
    {
        return;
    }
    // The sculpt brushes, a row of buttons at a time.
    ImGui::Spacing();
    for(size_t first = 0; first < SCULPT_MODES.size(); first += SCULPT_MODES_PER_ROW)
    {
        std::array<brush_view::segment, SCULPT_MODES_PER_ROW> row{};
        for(size_t i = 0; i < SCULPT_MODES_PER_ROW; ++i)
        {
            const auto& button = SCULPT_MODES[first + i];
            row[i] = {button.label, button.tooltip, brush.mode == button.mode};
        }
        ImGui::PushID(int(first));
        if(const auto pressed =
               brush_view::draw_segments("##sculpt_brushes", row.data(), row.size(), ImGui::GetFrameHeight()))
        {
            brush.mode = SCULPT_MODES[first + *pressed].mode;
            sculpt_mode_ = brush.mode;
        }
        ImGui::PopID();
    }
}

void terrain_tool::draw_brush_settings(terrain_brush_settings& brush)
{
    brush_view::draw_slider_row("Radius",
                                &brush.radius,
                                MIN_RADIUS,
                                MAX_RADIUS,
                                "%.1f m",
                                "The brush's radius, in metres. [ and ] make it smaller and larger.",
                                ImGuiSliderFlags_Logarithmic);
    brush_view::draw_slider_row("Strength",
                                &brush.strength,
                                0.01f,
                                1.0f,
                                "%.2f",
                                "How fast the brush works while it is held.");
    brush_view::draw_slider_row("Hardness",
                                &brush.hardness,
                                0.0f,
                                1.0f,
                                "%.2f",
                                "How much of the brush works at full strength before its edge fades out: 0 fades from "
                                "the centre, 1 not at all.");
    switch(brush.mode)
    {
        case terrain_brush_mode::flatten:
            brush_view::draw_slider_row(
                "Terrace Step",
                &brush.terrace_step,
                0.0f,
                20.0f,
                "%.1f m",
                "0 levels the ground at the height the stroke starts on. Above 0, the brush steps "
                "the ground into terraces this many metres apart.");
            break;
        case terrain_brush_mode::erode:
            brush_view::draw_slider_row(
                "Talus Angle",
                &brush.talus_angle,
                5.0f,
                80.0f,
                "%.0f deg",
                "The steepest slope the ground keeps. Steeper ground slides down until it rests at "
                "this angle.");
            break;
        case terrain_brush_mode::noise:
            brush_view::draw_slider_row("Noise Size",
                                        &brush.noise_size,
                                        0.5f,
                                        100.0f,
                                        "%.1f m",
                                        "The size of the largest bumps, in metres.",
                                        ImGuiSliderFlags_Logarithmic);
            break;
        default:
            break;
    }
}

void terrain_tool::draw_palette(entt::handle terrain, terrain_brush_settings& brush, float bottom)
{
    const auto& layers = terrain.get<terrain_component>().get_layers();
    if(layers.empty())
    {
        ImGui::TextWrapped("The terrain has no layers yet. Add some under Layers in the Inspector to paint them.");
        return;
    }
    const uint32_t painted = get_paint_layer(terrain, brush);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Layers");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", get_layer_name(layers, painted).c_str());
    const auto draw_layer = [&](size_t position, float width)
    {
        const auto& albedo = layers[position].albedo;
        const std::string name = get_layer_name(layers, uint32_t(position));
        content_card_view card;
        card.name = name;
        // A layer whose albedo has no compiled file yet shows its glyph: loading it would read the source.
        if(albedo && has_compiled_file(albedo))
        {
            card.texture = ImGui::ToId(albedo, 0, IMGUI_FLAGS_NONE);
            card.texture_size = ImGui::GetSize(albedo);
        }
        card.glyph = ICON_MDI_LAYERS;
        card.is_selected = painted == position;
        card.is_current = card.is_selected;
        card.size = width;
        const bool is_pressed = draw_content_card(card, ImGui::GetID("##layer"));
        ImGui::SetItemTooltip("%s", name.c_str());
        return is_pressed;
    };
    if(const auto clicked = brush_view::draw_card_grid("##layer_cards", layers.size(), bottom, draw_layer))
    {
        brush.layer = uint32_t(*clicked);
    }
}

void terrain_tool::draw_footer(entt::handle terrain, const terrain_brush_settings& brush, bool is_active)
{
    const float start = ImGui::GetCursorPosY();
    ImGui::Separator();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s",
                        is_active ? get_mode_hint(brush)
                                  : "Clicks in the view select, as they do without the terrain tool.");
    ImGui::PopTextWrapPos();
    if(ImGui::Button(ICON_MDI_EXPORT " Export Heights"))
    {
        export_heights(terrain.get<terrain_component>());
    }
    ImGui::SetItemTooltip("Writes the terrain's heights, one pixel a sample, to an EXR image that a Terrain Heightmap "
                          "modifier reads back.");
    footer_height_ = ImGui::GetCursorPosY() - start;
}

auto terrain_tool::get_summary(entt::handle terrain, const terrain_brush_service& brushes) -> std::string
{
    const auto& brush = brushes.settings;
    if(!brushes.is_tool_active)
    {
        return "Select";
    }
    std::string summary;
    if(brush.mode == terrain_brush_mode::paint)
    {
        const auto& layers = terrain.get<terrain_component>().get_layers();
        summary =
            layers.empty() ? "Paint, no layer" : "Paint " + get_layer_name(layers, get_paint_layer(terrain, brush));
    }
    else
    {
        const auto button = std::find_if(SCULPT_MODES.begin(),
                                         SCULPT_MODES.end(),
                                         [&](const brush_mode_button& candidate)
                                         {
                                             return candidate.mode == brush.mode;
                                         });
        summary = button != SCULPT_MODES.end() ? button->label : "Sculpt";
    }
    return summary + fmt::format(", {:.1f} m", brush.radius);
}

auto terrain_tool::draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& area) -> hpp::optional<ImRect>
{
    const auto terrain = find_terrain(em);
    if(!terrain)
    {
        return {};
    }
    auto& brushes = ctx.get_cached<terrain_brush_service>();
    auto& brush = brushes.settings;
    // Before the footer was drawn once, room for its hint on two lines and its button.
    if(footer_height_ <= 0.0f)
    {
        footer_height_ = ImGui::GetTextLineHeightWithSpacing() * 2.0f + ImGui::GetFrameHeightWithSpacing();
    }
    brush_view::panel_frame frame;
    if(brush_view::begin_panel("##terrain_tool", area, frame))
    {
        brush_view::draw_panel_header(ICON_MDI_IMAGE_FILTER_HDR,
                                      TERRAIN_PANEL_TITLE,
                                      terrain,
                                      is_folded_,
                                      [&]()
                                      {
                                          return get_summary(terrain, brushes);
                                      });
        if(!is_folded_)
        {
            draw_modes(brushes);
            if(brushes.is_tool_active)
            {
                ImGui::Spacing();
                draw_brush_settings(brush);
                if(brush.mode == terrain_brush_mode::paint)
                {
                    ImGui::Separator();
                    draw_palette(terrain,
                                 brush,
                                 frame.get_content_bottom() - footer_height_ - ImGui::GetStyle().ItemSpacing.y);
                }
            }
            draw_footer(terrain, brush, brushes.is_tool_active);
        }
    }
    return brush_view::end_panel();
}

} // namespace unravel
