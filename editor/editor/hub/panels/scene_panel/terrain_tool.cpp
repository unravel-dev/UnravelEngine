#include "terrain_tool.h"

#include <editor/editing/editing_manager.h>
#include <editor/shortcuts.h>
#include <editor/terrain/terrain_brush.h>

#include <engine/assets/impl/asset_reader.h>
#include <engine/engine.h>
#include <engine/play_mode.h>
#include <engine/rendering/camera.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <filedialog/filedialog.h>
#include <logging/logging.h>

#include <array>
#include <cmath>
#include <string>

namespace unravel
{

namespace
{
/// Points around the brush's ring.
constexpr int RING_POINTS = 48;
/// The farthest the brush finds the ground under the mouse, in metres.
constexpr float MAX_BRUSH_DISTANCE = 100000.0f;
/// The radius a press of [ or ] scales the brush's by.
constexpr float RADIUS_STEP = 1.25f;
constexpr float MIN_RADIUS = 0.5f;
constexpr float MAX_RADIUS = 200.0f;
/// The edge of a layer's swatch in the paint palette, in font heights.
constexpr float SWATCH_SIZE = 2.6f;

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

/// @p point of @p camera's viewport as the point of the image showing it, which a forced render size can scale.
auto viewport_to_image(const camera& camera, const ImRect& image, const math::vec3& point) -> ImVec2
{
    const auto& viewport = camera.get_viewport_size();
    return {image.Min.x + (point.x - image.Min.x) * image.GetWidth() / float(viewport.width),
            image.Min.y + (point.y - image.Min.y) * image.GetHeight() / float(viewport.height)};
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
    const auto selections = em.try_get_selections_as<entt::handle>();
    const bool is_one_entity = selections.size() == 1 && selections.front() != nullptr && selections.front()->valid();
    if(!is_one_entity || !selections.front()->all_of<terrain_component>())
    {
        return {};
    }
    return *selections.front();
}

auto terrain_tool::find_point(const camera& camera, const ImRect& image, entt::handle terrain, math::vec3& point) const -> bool
{
    const ImVec2 mouse = ImGui::GetMousePos();
    if(!image.Contains(mouse) || image.GetWidth() <= 0.0f || image.GetHeight() <= 0.0f)
    {
        return false;
    }
    const auto& viewport = camera.get_viewport_size();
    const math::vec2 viewport_point(image.Min.x + (mouse.x - image.Min.x) * float(viewport.width) / image.GetWidth(),
                                    image.Min.y + (mouse.y - image.Min.y) * float(viewport.height) / image.GetHeight());
    math::vec3 start;
    math::vec3 direction;
    if(!camera.viewport_to_ray(viewport_point, start, direction))
    {
        return false;
    }
    const auto& component = terrain.get<terrain_component>();
    const auto& data = component.get_data();
    if(!data)
    {
        return false;
    }
    const math::vec3 origin = component.get_origin();
    const auto hit = data->raycast(start - origin, math::normalize(direction), MAX_BRUSH_DISTANCE);
    if(!hit)
    {
        return false;
    }
    point = hit->position + origin;
    return true;
}

void terrain_tool::draw_ring(const camera& camera, const ImRect& image, entt::handle terrain, const math::vec3& point) const
{
    const auto& brushes = engine::context().get_cached<terrain_brush_service>();
    const auto& brush = brushes.settings;
    const auto& component = terrain.get<terrain_component>();
    std::array<ImVec2, RING_POINTS> ring{};
    int count = 0;
    for(int i = 0; i < RING_POINTS; ++i)
    {
        const float angle = float(i) / float(RING_POINTS) * math::two_pi<float>();
        math::vec3 around = point + math::vec3(std::cos(angle), 0.0f, std::sin(angle)) * brush.radius;
        around.y = component.sample_height(around).value_or(point.y);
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
    const bool turns_around = brush.mode == terrain_brush_mode::raise || brush.mode == terrain_brush_mode::lower ||
                              brush.mode == terrain_brush_mode::noise || brush.mode == terrain_brush_mode::hole;
    const bool is_inverted = ImGui::GetIO().KeyShift && turns_around;
    const ImU32 color = brush.mode == terrain_brush_mode::paint ? IM_COL32(120, 200, 255, 230)
                        : is_inverted                           ? IM_COL32(255, 140, 110, 230)
                                                                : IM_COL32(255, 220, 120, 230);
    draw_list->AddPolyline(ring.data(), count, color, ImDrawFlags_Closed, 2.0f);
    const ImVec2 centre = viewport_to_image(camera, image, camera.world_to_viewport(point));
    draw_list->AddCircleFilled(centre, 3.0f, color);
    // A ramp under way shows the line it lays.
    if(const auto start = brushes.get_ramp_start(); start && camera.world_to_view_depth(*start) > 0.0f)
    {
        draw_list->AddLine(viewport_to_image(camera, image, camera.world_to_viewport(*start)), centre, color, 2.0f);
    }
}

auto terrain_tool::update(rtti::context& ctx, editing_manager& em, const camera& camera, const ImRect& image) -> bool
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
    if(ImGui::IsKeyPressed(ImGuiKey_LeftBracket))
    {
        brush.radius = std::max(brush.radius / RADIUS_STEP, MIN_RADIUS);
    }
    if(ImGui::IsKeyPressed(ImGuiKey_RightBracket))
    {
        brush.radius = std::min(brush.radius * RADIUS_STEP, MAX_RADIUS);
    }
}

void terrain_tool::draw_mode_buttons(terrain_brush_service& brushes)
{
    auto& brush = brushes.settings;
    if(ImGui::RadioButton("Select", !brushes.is_tool_active))
    {
        brushes.is_tool_active = false;
    }
    ImGui::SetItemTooltip("Clicks in the view select, as they do without the terrain tool.");
    ImGui::SameLine();
    if(ImGui::RadioButton("Paint", brushes.is_tool_active && brush.mode == terrain_brush_mode::paint))
    {
        brushes.is_tool_active = true;
        brush.mode = terrain_brush_mode::paint;
    }
    ImGui::SetItemTooltip("Paints the chosen layer under the brush. Hold Shift to take it away.");
    for(size_t i = 0; i < SCULPT_MODES.size(); ++i)
    {
        const auto& button = SCULPT_MODES[i];
        if(i % 4 != 0)
        {
            ImGui::SameLine();
        }
        if(ImGui::RadioButton(button.label, brushes.is_tool_active && brush.mode == button.mode))
        {
            brushes.is_tool_active = true;
            brush.mode = button.mode;
        }
        ImGui::SetItemTooltip("%s", button.tooltip);
    }
}

void terrain_tool::draw_brush_settings(terrain_brush_settings& brush)
{
    const float label_width = ImGui::GetFontSize() * 5.5f;
    const auto slider = [&](const char* label, float* value, float min, float max, const char* format, const char* tooltip, ImGuiSliderFlags flags = 0)
    {
        ImGui::SetNextItemWidth(-label_width);
        ImGui::SliderFloat(label, value, min, max, format, flags);
        ImGui::SetItemTooltip("%s", tooltip);
    };
    slider("Radius", &brush.radius, MIN_RADIUS, MAX_RADIUS, "%.1f m", "The brush's radius, in metres. [ and ] make it smaller and larger.", ImGuiSliderFlags_Logarithmic);
    slider("Strength", &brush.strength, 0.01f, 1.0f, "%.2f", "How fast the brush works while it is held.");
    slider("Hardness", &brush.hardness, 0.0f, 1.0f, "%.2f", "How much of the brush works at full strength before its edge fades out: 0 fades from the centre, 1 not at all.");
    switch(brush.mode)
    {
        case terrain_brush_mode::flatten:
            slider("Terrace Step", &brush.terrace_step, 0.0f, 20.0f, "%.1f m", "0 levels the ground at the height the stroke starts on. Above 0, the brush steps the ground into terraces this many metres apart.");
            break;
        case terrain_brush_mode::erode:
            slider("Talus Angle", &brush.talus_angle, 5.0f, 80.0f, "%.0f deg", "The steepest slope the ground keeps. Steeper ground slides down until it rests at this angle.");
            break;
        case terrain_brush_mode::noise:
            slider("Noise Size", &brush.noise_size, 0.5f, 100.0f, "%.1f m", "The size of the largest bumps, in metres.", ImGuiSliderFlags_Logarithmic);
            break;
        default:
            break;
    }
}

void terrain_tool::draw_palette(entt::handle terrain, terrain_brush_settings& brush)
{
    const auto& layers = terrain.get<terrain_component>().get_layers();
    if(layers.empty())
    {
        ImGui::TextWrapped("The terrain has no layers yet. Add some under Layers in the Inspector to paint them.");
        return;
    }
    brush.layer = std::min(brush.layer, uint32_t(layers.size() - 1));
    const float swatch = ImGui::GetFontSize() * SWATCH_SIZE;
    const float available = ImGui::GetContentRegionAvail().x;
    const int per_row = std::max(1, int(available / (swatch + ImGui::GetStyle().ItemSpacing.x)));
    for(uint32_t index = 0; index < uint32_t(layers.size()); ++index)
    {
        if(index % uint32_t(per_row) != 0)
        {
            ImGui::SameLine();
        }
        ImGui::PushID(int(index));
        const auto& albedo = layers[index].albedo;
        const bool is_chosen = brush.layer == index;
        const ImU32 border = is_chosen ? IM_COL32(120, 200, 255, 255) : IM_COL32(0, 0, 0, 0);
        bool clicked = false;
        if(albedo && has_compiled_file(albedo))
        {
            clicked = ImGui::ImageButton("##swatch", ImGui::ToId(albedo, 0, IMGUI_FLAGS_NONE), ImVec2(swatch, swatch));
        }
        else
        {
            clicked = ImGui::Button("##swatch", ImVec2(swatch + ImGui::GetStyle().FramePadding.x * 2.0f, swatch + ImGui::GetStyle().FramePadding.y * 2.0f));
        }
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), border, 0.0f, 0, 2.0f);
        if(clicked)
        {
            brush.layer = index;
        }
        ImGui::SetItemTooltip("%s", get_layer_name(layers, index).c_str());
        ImGui::PopID();
    }
    ImGui::TextUnformatted(get_layer_name(layers, brush.layer).c_str());
}

void terrain_tool::draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& view)
{
    const auto terrain = find_terrain(em);
    if(!terrain)
    {
        return;
    }
    auto& brushes = ctx.get_cached<terrain_brush_service>();
    auto& brush = brushes.settings;
    const float font = ImGui::GetFontSize();
    const float width = font * 22.0f;
    ImGui::SetCursorScreenPos(ImVec2(view.Min.x + font * 0.5f, view.Min.y + font * 2.5f));
    if(!ImGui::BeginChild("##terrain_tool",
                          ImVec2(width, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar))
    {
        ImGui::EndChild();
        return;
    }
    ImGui::TextUnformatted("Terrain");
    draw_mode_buttons(brushes);
    if(brushes.is_tool_active)
    {
        ImGui::Separator();
        draw_brush_settings(brush);
        if(brush.mode == terrain_brush_mode::paint)
        {
            draw_palette(terrain, brush);
        }
        ImGui::TextDisabled("%s", get_mode_hint(brush));
    }
    ImGui::Separator();
    if(ImGui::Button("Export Heights"))
    {
        export_heights(terrain.get<terrain_component>());
    }
    ImGui::SetItemTooltip("Writes the terrain's heights, one pixel a sample, to an EXR image that a Terrain Heightmap modifier reads back.");
    ImGui::EndChild();
}

} // namespace unravel
