#include "inspector_camera.h"
#include "inspectors.h"
#include "multi_edit.h"
#include "imgui_widgets/tooltips.h"

#include <editor/editing/editing_manager.h>
#include <editor/hub/panels/entity_panel.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/integration/imgui_style.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/ecs/systems/camera_system.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/render_texture.h>
#include <entt/entity/helper.hpp>
#include <hpp/optional.hpp>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace unravel
{
namespace
{
constexpr const char* CAMERA_TARGET_ROW = "target";
constexpr const char* CAMERA_ORDER_ROW = "order";
constexpr const char* CAMERA_VIEWPORT_RECT_ROW = "viewport_rect";
constexpr const char* CAMERA_BACKGROUND_ROW = "background";

/// Whether the asset at @p key suits a camera's Target: only a Render Texture takes a camera's image.
auto get_camera_target_fit(const std::string& key) -> asset_fit
{
    if(is_render_texture_key(key))
    {
        return {asset_fit::state::fits, "The camera renders into it."};
    }
    return {asset_fit::state::unfit, "An image texture: a camera renders only into a Render Texture."};
}

/// The Target's picker offers Render Textures, and a Target that holds another texture says so at its row.
void add_target_notes(const camera_component& data, row_notes& notes)
{
    notes.set_fit_rule(CAMERA_TARGET_ROW,
                       {"Render Texture",
                        [](const std::string& key)
                        {
                            return get_camera_target_fit(key);
                        }});
    if(!data.has_target() || is_render_texture_key(data.get_target().id()))
    {
        return;
    }
    row_note note;
    note.text = "This texture is an image, not a Render Texture, so the camera renders nothing. Pick a Render "
                "Texture, or make one with Create > Render Texture in the Content Browser.";
    notes.add(CAMERA_TARGET_ROW, std::move(note));
}

/// A Transparent background over a Target that keeps no alpha says so at its row.
void add_background_notes(const camera_component& data, row_notes& notes)
{
    const auto texture = data.get_target_texture();
    const bool keeps_no_alpha = texture && get_render_texture_image(*texture) == render_texture_image::scene_light;
    if(data.get_background() != camera_background::transparent || !keeps_no_alpha)
    {
        return;
    }
    row_note note;
    note.text = "A Scene Light texture keeps no alpha, so the background shows black. Set the texture's Image to Final "
                "to keep it transparent.";
    notes.add(CAMERA_BACKGROUND_ROW, std::move(note));
}

/// The entity of @p scn whose Camera is @p data; empty when it is none.
auto find_camera_entity(scene& scn, const camera_component& data) -> entt::handle
{
    const auto entity = entt::to_entity(scn.registry->storage<camera_component>(), data);
    if(entity == entt::null)
    {
        return {};
    }
    return scn.create_handle(entity);
}

/// An active screen camera that draws nothing on the game's screen says why at its row: its Viewport Rect has no area,
/// or a camera drawn after it covers all of its rect.
void add_screen_notes(rtti::context& ctx, scene& scn, entt::handle camera, row_notes& notes)
{
    const auto& data = camera.get<camera_component>();
    const auto& screen_size = ctx.get_cached<rendering_system>().get_game_view_size();
    if(data.has_target() || !camera.all_of<active_component>() || !screen_size.is_valid())
    {
        return;
    }
    if(!data.get_screen_rect(screen_size).size().is_valid())
    {
        row_note note;
        note.text = "The rect has no area on the screen, so the camera draws nothing. Give it a width and a height.";
        notes.add(CAMERA_VIEWPORT_RECT_ROW, std::move(note));
        return;
    }
    const auto hider = make_screen_layout(scn, screen_size).find_hider(camera);
    if(!hider)
    {
        return;
    }
    row_note note;
    note.text = fmt::format("{} draws after this camera and covers all of its rect, so this camera does not render. "
                            "Raise this camera's Order over it, change either camera's Viewport Rect, or give this "
                            "camera a Target to render into a texture.",
                            entity_panel::get_entity_name(hider));
    notes.add(CAMERA_ORDER_ROW, std::move(note));
}

/// The camera whose rows are drawn, for the picture of the screen its Viewport Rect is edited on: the scene it is in
/// and its entity. Empty while no camera's rows are drawn.
struct inspected_screen_camera
{
    scene* scn{};
    entt::handle camera;
};
inspected_screen_camera g_inspected_screen_camera;

/// The tallest the picture of the screen gets, in font heights: in a wide inspector it is narrower than the row.
constexpr float VIEWPORT_RECT_CANVAS_MAX_HEIGHT_EM = 9.0f;
/// The screen's width over its height while the Game view has no size yet.
constexpr float VIEWPORT_RECT_DEFAULT_ASPECT = 16.0f / 9.0f;
/// How near an edge the pointer takes it, in font heights.
constexpr float VIEWPORT_RECT_GRAB_EM = 0.4f;
/// How near a guide an edge snaps to it, in font heights.
constexpr float VIEWPORT_RECT_SNAP_EM = 0.45f;
/// The side of an edge's handle, in font heights.
constexpr float VIEWPORT_RECT_HANDLE_EM = 0.38f;
/// The thickness of the rect's outline, in font heights.
constexpr float VIEWPORT_RECT_LINE_EM = 0.1f;
/// How far the pointer moves, in pixels, before a press on the picture drags.
constexpr float VIEWPORT_RECT_DRAG_THRESHOLD = 3.0f;
/// The narrowest a drag makes the rect, as a share of the screen.
constexpr float VIEWPORT_RECT_MIN_SHARE = 0.02f;
/// What an edge placed freely rounds to, as a share of the screen.
constexpr float VIEWPORT_RECT_FREE_STEP = 0.001f;
/// How much a number moves per pixel its field is dragged.
constexpr float VIEWPORT_RECT_FIELD_SPEED = 0.002f;
/// Below this width, in font heights, the four numbers take two lines.
constexpr float VIEWPORT_RECT_ONE_LINE_EM = 16.0f;
/// The height of a layout's picture in the presets menu, in font heights.
constexpr float VIEWPORT_RECT_TILE_EM = 2.0f;
constexpr const char* VIEWPORT_RECT_PRESETS_POPUP = "##viewport_rect_presets";
/// The shares every edge snaps to: the screen's sides, quarters, thirds and middle.
constexpr std::array<float, 7> VIEWPORT_RECT_SCREEN_GUIDES{
    {0.0f, 0.25f, 1.0f / 3.0f, 0.5f, 2.0f / 3.0f, 0.75f, 1.0f}};

/// The parts of a rect a drag on the picture takes: one edge, two at a corner, or all four, which moves it.
namespace viewport_rect_parts
{
constexpr std::uint8_t none = 0;
constexpr std::uint8_t left = 1 << 0;
constexpr std::uint8_t right = 1 << 1;
constexpr std::uint8_t top = 1 << 2;
constexpr std::uint8_t bottom = 1 << 3;
constexpr std::uint8_t all = left | right | top | bottom;
} // namespace viewport_rect_parts

/// Another screen camera the picture shows: its entity and the part of the screen it draws.
struct viewport_rect_neighbour
{
    entt::handle camera;
    viewport_rect rect;
};

/// What the picture of the screen shows besides the edited rect, and what the rect's edges snap to.
struct viewport_rect_screen
{
    /// The Game view's size in pixels; zero before it has one.
    usize32_t size{};
    /// Its width over its height.
    float aspect{VIEWPORT_RECT_DEFAULT_ASPECT};
    /// The scene's other active screen cameras, in the order they draw.
    std::vector<viewport_rect_neighbour> cameras;
    /// How many of them draw before the edited camera, under it.
    size_t drawn_before{};
};

/// Adds the active screen cameras of @p scn other than @p edited to the picture.
void add_viewport_rect_neighbours(scene& scn, entt::handle edited, viewport_rect_screen& screen)
{
    const auto cameras = collect_ordered_cameras(scn, camera_kind::screen);
    // A camera that does not draw (an inactive one) is drawn over the others.
    screen.drawn_before = cameras.size();
    for(const auto& camera : cameras)
    {
        if(camera == edited)
        {
            screen.drawn_before = screen.cameras.size();
            continue;
        }
        screen.cameras.push_back({camera, camera.get<camera_component>().get_viewport_rect()});
    }
}

/// The screen the Game view shows, and the screen cameras of the camera whose rows are drawn.
auto gather_viewport_rect_screen(rtti::context& ctx) -> viewport_rect_screen
{
    viewport_rect_screen screen;
    screen.size = ctx.get_cached<rendering_system>().get_game_view_size();
    if(screen.size.is_valid())
    {
        screen.aspect = float(screen.size.width) / float(screen.size.height);
    }
    const auto& inspected = g_inspected_screen_camera;
    if(inspected.camera)
    {
        add_viewport_rect_neighbours(*inspected.scn, inspected.camera, screen);
    }
    return screen;
}

/// Where the picture of the screen sits in the window, and its size.
struct viewport_rect_canvas
{
    ImVec2 min;
    ImVec2 size;

    /// The point of the window at a share of the screen across and down.
    auto to_window(float share_x, float share_y) const -> ImVec2
    {
        return {min.x + share_x * size.x, min.y + share_y * size.y};
    }
    /// The part of the window that shows @p rect.
    auto to_window(const viewport_rect& rect) const -> ImRect
    {
        return {to_window(rect.x, rect.y), to_window(rect.x + rect.width, rect.y + rect.height)};
    }
    auto get_max() const -> ImVec2
    {
        return {min.x + size.x, min.y + size.y};
    }
};

/// The picture as wide as the row and as tall as the screen's shape makes it, up to
/// VIEWPORT_RECT_CANVAS_MAX_HEIGHT_EM: narrower then, centered in the row.
auto place_viewport_rect_canvas(const ImVec2& row_start, float row_width, float aspect) -> viewport_rect_canvas
{
    const float max_height = VIEWPORT_RECT_CANVAS_MAX_HEIGHT_EM * ImGui::GetFontSize();
    ImVec2 size(row_width, row_width / aspect);
    if(size.y > max_height)
    {
        size = ImVec2(max_height * aspect, max_height);
    }
    size = ImVec2(std::max(1.0f, ImFloor(size.x)), std::max(1.0f, ImFloor(size.y)));
    return {ImVec2(ImFloor(row_start.x + (row_width - size.x) * 0.5f), row_start.y), size};
}

/// The part of @p rect a press at @p point takes: an edge within reach, two at a corner, or the whole rect inside it.
/// Inside a rect too small to keep room to move it between its edges' reach, a press moves it.
auto find_viewport_rect_part(const viewport_rect_canvas& canvas, const viewport_rect& rect, const ImVec2& point)
    -> std::uint8_t
{
    namespace parts = viewport_rect_parts;
    const ImRect shown = canvas.to_window(rect);
    const float grab = VIEWPORT_RECT_GRAB_EM * ImGui::GetFontSize();
    ImRect reach = shown;
    reach.Expand(grab);
    if(!reach.Contains(point))
    {
        return parts::none;
    }
    const bool is_inside = shown.Contains(point);
    const bool takes_side_x = !is_inside || shown.GetWidth() > 3.0f * grab;
    const bool takes_side_y = !is_inside || shown.GetHeight() > 3.0f * grab;
    const float to_left = std::abs(point.x - shown.Min.x);
    const float to_right = std::abs(point.x - shown.Max.x);
    const float to_top = std::abs(point.y - shown.Min.y);
    const float to_bottom = std::abs(point.y - shown.Max.y);
    std::uint8_t part = parts::none;
    if(takes_side_x && std::min(to_left, to_right) <= grab)
    {
        part |= to_left <= to_right ? parts::left : parts::right;
    }
    if(takes_side_y && std::min(to_top, to_bottom) <= grab)
    {
        part |= to_top <= to_bottom ? parts::top : parts::bottom;
    }
    if(part == parts::none && is_inside)
    {
        return parts::all;
    }
    return part;
}

/// The pointer that says what a drag of @p part does.
auto get_viewport_rect_cursor(std::uint8_t part) -> ImGuiMouseCursor
{
    namespace parts = viewport_rect_parts;
    if(part == parts::all)
    {
        return ImGuiMouseCursor_ResizeAll;
    }
    const bool takes_x = (part & (parts::left | parts::right)) != 0;
    const bool takes_y = (part & (parts::top | parts::bottom)) != 0;
    if(takes_x && takes_y)
    {
        const bool is_main_diagonal = ((part & parts::left) != 0) == ((part & parts::top) != 0);
        return is_main_diagonal ? ImGuiMouseCursor_ResizeNWSE : ImGuiMouseCursor_ResizeNESW;
    }
    if(takes_x)
    {
        return ImGuiMouseCursor_ResizeEW;
    }
    if(takes_y)
    {
        return ImGuiMouseCursor_ResizeNS;
    }
    return ImGuiMouseCursor_Arrow;
}

/// Where an edge lands: on a guide it snapped to, or rounded to VIEWPORT_RECT_FREE_STEP.
struct viewport_rect_snap
{
    float value{};
    bool is_snapped{};
};

/// The guide nearest @p value within @p reach (none with a negative reach), or @p value rounded.
auto snap_viewport_rect_edge(float value, const std::vector<float>& guides, float reach) -> viewport_rect_snap
{
    viewport_rect_snap snap{std::round(value / VIEWPORT_RECT_FREE_STEP) * VIEWPORT_RECT_FREE_STEP, false};
    float nearest = reach;
    for(const float guide : guides)
    {
        const float distance = std::abs(value - guide);
        if(distance <= nearest)
        {
            snap = {guide, true};
            nearest = distance;
        }
    }
    return snap;
}

/// @p value snapped as snap_viewport_rect_edge snaps it, then kept within [@p low, @p high]: snapped only while the
/// guide it took lies within.
auto snap_viewport_rect_edge_within(float value, float low, float high, const std::vector<float>& guides, float reach)
    -> viewport_rect_snap
{
    const auto snap = snap_viewport_rect_edge(value, guides, reach);
    const float kept = std::clamp(snap.value, low, high);
    return {kept, snap.is_snapped && kept == snap.value};
}

/// A rect along one axis: its two edges as shares of the screen, and the guide an edge snapped to (negative for none).
struct viewport_rect_span
{
    float low{};
    float high{};
    float snapped{-1.0f};
};

/// @p start moved by @p delta, its size kept and the screen holding it: the edge nearer a guide snaps, and the other
/// follows. A span that hangs past the screen's far side may stay as far past it as it started.
auto move_viewport_rect_span(const viewport_rect_span& start,
                             float delta,
                             const std::vector<float>& guides,
                             float reach) -> viewport_rect_span
{
    const float size = start.high - start.low;
    const float room = std::max({0.0f, 1.0f - size, start.low});
    const float low = std::clamp(start.low + delta, 0.0f, room);
    const auto low_snap = snap_viewport_rect_edge(low, guides, reach);
    const auto high_snap = snap_viewport_rect_edge(low + size, guides, reach);
    viewport_rect_span span{low_snap.value};
    const bool takes_high = high_snap.is_snapped && (!low_snap.is_snapped || std::abs(high_snap.value - (low + size)) <
                                                                                  std::abs(low_snap.value - low));
    if(takes_high)
    {
        span.low = high_snap.value - size;
        span.snapped = high_snap.value;
    }
    else if(low_snap.is_snapped)
    {
        span.snapped = low_snap.value;
    }
    span.low = std::clamp(span.low, 0.0f, room);
    span.high = span.low + size;
    return span;
}

/// @p start with the edges a drag takes moved by @p delta: both (a move), the low one, the high one, or neither. An
/// edge stays on the screen and VIEWPORT_RECT_MIN_SHARE from the other.
auto drag_viewport_rect_span(const viewport_rect_span& start,
                             float delta,
                             bool takes_low,
                             bool takes_high,
                             const std::vector<float>& guides,
                             float reach) -> viewport_rect_span
{
    if(takes_low && takes_high)
    {
        return move_viewport_rect_span(start, delta, guides, reach);
    }
    viewport_rect_span span = start;
    viewport_rect_snap snap{};
    if(takes_low)
    {
        snap = snap_viewport_rect_edge_within(start.low + delta,
                                              0.0f,
                                              std::max(0.0f, start.high - VIEWPORT_RECT_MIN_SHARE),
                                              guides,
                                              reach);
        span.low = snap.value;
    }
    else if(takes_high)
    {
        snap = snap_viewport_rect_edge_within(start.high + delta,
                                              std::min(1.0f, start.low + VIEWPORT_RECT_MIN_SHARE),
                                              1.0f,
                                              guides,
                                              reach);
        span.high = snap.value;
    }
    span.snapped = snap.is_snapped ? snap.value : -1.0f;
    return span;
}

/// The shares edges snap to along one axis: the screen's guides and the other cameras' edges, the low edge at
/// @p offset in each rect and its size at @p extent.
auto make_viewport_rect_guides(const viewport_rect_screen& screen,
                               float viewport_rect::*offset,
                               float viewport_rect::*extent) -> std::vector<float>
{
    std::vector<float> guides(VIEWPORT_RECT_SCREEN_GUIDES.begin(), VIEWPORT_RECT_SCREEN_GUIDES.end());
    guides.reserve(guides.size() + 2 * screen.cameras.size());
    for(const auto& camera : screen.cameras)
    {
        guides.push_back(camera.rect.*offset);
        guides.push_back(camera.rect.*offset + camera.rect.*extent);
    }
    return guides;
}

/// The rect @p drag makes with the pointer moved by @p moved since the press; the guides it snapped to go into
/// @p drag. With @p is_snapping off, edges round to VIEWPORT_RECT_FREE_STEP only.
auto drag_viewport_rect(viewport_rect_drag& drag,
                        const viewport_rect_canvas& canvas,
                        const viewport_rect_screen& screen,
                        const ImVec2& moved,
                        bool is_snapping) -> viewport_rect
{
    namespace parts = viewport_rect_parts;
    const float reach = is_snapping ? VIEWPORT_RECT_SNAP_EM * ImGui::GetFontSize() : -1.0f;
    const auto& start = drag.start;
    const auto x = drag_viewport_rect_span({start.x, start.x + start.width},
                                           moved.x / canvas.size.x,
                                           (drag.part & parts::left) != 0,
                                           (drag.part & parts::right) != 0,
                                           make_viewport_rect_guides(screen, &viewport_rect::x, &viewport_rect::width),
                                           reach / canvas.size.x);
    const auto y = drag_viewport_rect_span({start.y, start.y + start.height},
                                           moved.y / canvas.size.y,
                                           (drag.part & parts::top) != 0,
                                           (drag.part & parts::bottom) != 0,
                                           make_viewport_rect_guides(screen, &viewport_rect::y, &viewport_rect::height),
                                           reach / canvas.size.y);
    drag.snapped_x = x.snapped;
    drag.snapped_y = y.snapped;
    return {x.low, y.low, x.high - x.low, y.high - y.low};
}

/// How the picture draws the edited rect this frame.
struct viewport_rect_look
{
    /// The part the pointer is over, or the drag takes.
    std::uint8_t part{};
    bool is_hovered{};
    bool is_dragging{};
    /// Whether the rect can be dragged: its handles show.
    bool is_editable{};
};

auto get_viewport_rect_accent(float alpha) -> ImU32
{
    ImVec4 accent = imgui_style::get_accent_color();
    accent.w *= alpha;
    return ImGui::ColorConvertFloat4ToU32(accent);
}

/// Another camera's rect, tinted and named, opaque enough that a camera drawn over the edited one covers it.
void draw_viewport_rect_neighbour(ImDrawList* draw_list,
                                  const viewport_rect_canvas& canvas,
                                  const viewport_rect_neighbour& camera)
{
    const ImRect shown = canvas.to_window(camera.rect);
    draw_list->AddRectFilled(shown.Min, shown.Max, ImGui::GetColorU32(ImGuiCol_FrameBg));
    draw_list->AddRectFilled(shown.Min, shown.Max, ImGui::GetColorU32(ImGuiCol_Text, 0.07f));
    draw_list->AddRect(shown.Min, shown.Max, ImGui::GetColorU32(ImGuiCol_Text, 0.3f));
    const float padding = ImGui::GetStyle().FramePadding.x * 0.5f;
    if(shown.GetHeight() < ImGui::GetFontSize() + 2.0f * padding)
    {
        return;
    }
    const auto name = entity_panel::get_entity_name(camera.camera);
    draw_list->PushClipRect(shown.Min, shown.Max, true);
    draw_list->AddText(ImVec2(shown.Min.x + padding, shown.Min.y + padding),
                       imgui_style::get_muted_text_color_u32(),
                       name.c_str());
    draw_list->PopClipRect();
}

/// The handles on the edited rect's corners and on the middles of edges long enough to hold one; the handle of the
/// part the pointer is over, or the drag takes, in the accent.
void draw_viewport_rect_handles(ImDrawList* draw_list, const ImRect& shown, std::uint8_t active_part)
{
    namespace parts = viewport_rect_parts;
    struct handle
    {
        std::uint8_t part;
        float across;
        float down;
    };
    constexpr std::array<handle, 8> handles{{
        {parts::left | parts::top, 0.0f, 0.0f},
        {parts::top, 0.5f, 0.0f},
        {parts::right | parts::top, 1.0f, 0.0f},
        {parts::right, 1.0f, 0.5f},
        {parts::right | parts::bottom, 1.0f, 1.0f},
        {parts::bottom, 0.5f, 1.0f},
        {parts::left | parts::bottom, 0.0f, 1.0f},
        {parts::left, 0.0f, 0.5f},
    }};
    const float side = VIEWPORT_RECT_HANDLE_EM * ImGui::GetFontSize();
    const float half = ImFloor(side * 0.5f);
    for(const auto& h : handles)
    {
        const bool is_edge_middle = h.across == 0.5f || h.down == 0.5f;
        const float edge_length = h.across == 0.5f ? shown.GetWidth() : shown.GetHeight();
        if(is_edge_middle && edge_length < 4.0f * side)
        {
            continue;
        }
        const ImVec2 center(ImFloor(shown.Min.x + h.across * shown.GetWidth()),
                            ImFloor(shown.Min.y + h.down * shown.GetHeight()));
        const ImVec2 min(center.x - half, center.y - half);
        const ImVec2 max(center.x + half, center.y + half);
        const bool is_active = h.part == active_part;
        draw_list->AddRectFilled(min, max, is_active ? get_viewport_rect_accent(1.0f) : ImGui::GetColorU32(ImGuiCol_Text));
        draw_list->AddRect(min, max, get_viewport_rect_accent(1.0f));
    }
}

/// While a drag runs: the guides its edges snapped to across the picture, and the rect's size in pixels inside it.
void draw_viewport_rect_drag_marks(ImDrawList* draw_list,
                                   const viewport_rect_canvas& canvas,
                                   const viewport_rect& rect,
                                   const viewport_rect_screen& screen,
                                   const viewport_rect_drag& drag)
{
    const ImU32 guide_color = get_viewport_rect_accent(0.9f);
    if(drag.snapped_x >= 0.0f)
    {
        const float x = ImFloor(canvas.to_window(drag.snapped_x, 0.0f).x);
        draw_list->AddLine(ImVec2(x, canvas.min.y), ImVec2(x, canvas.get_max().y), guide_color);
    }
    if(drag.snapped_y >= 0.0f)
    {
        const float y = ImFloor(canvas.to_window(0.0f, drag.snapped_y).y);
        draw_list->AddLine(ImVec2(canvas.min.x, y), ImVec2(canvas.get_max().x, y), guide_color);
    }
    if(!screen.size.is_valid())
    {
        return;
    }
    const auto pixels = rect.to_pixels(screen.size);
    const auto text = fmt::format("{} x {}", pixels.width(), pixels.height());
    const ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
    const ImRect shown = canvas.to_window(rect);
    if(text_size.x + ImGui::GetFontSize() > shown.GetWidth() || text_size.y + ImGui::GetFontSize() > shown.GetHeight())
    {
        return;
    }
    const ImVec2 center = shown.GetCenter();
    draw_list->AddText(ImVec2(ImFloor(center.x - text_size.x * 0.5f), ImFloor(center.y - text_size.y * 0.5f)),
                       ImGui::GetColorU32(ImGuiCol_Text),
                       text.c_str());
}

/// The picture of the screen: its middle lines, the other screen cameras in the order they draw with the edited rect
/// among them, then the edited rect's outline and handles over all of them.
void draw_viewport_rect_canvas(ImDrawList* draw_list,
                               const viewport_rect_canvas& canvas,
                               const viewport_rect& rect,
                               const viewport_rect_screen& screen,
                               const viewport_rect_drag& drag,
                               const viewport_rect_look& look)
{
    const float rounding = ImGui::GetStyle().FrameRounding;
    const ImVec2 max = canvas.get_max();
    draw_list->AddRectFilled(canvas.min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);
    draw_list->PushClipRect(canvas.min, max, true);

    const ImU32 middle_color = ImGui::GetColorU32(ImGuiCol_Text, 0.08f);
    const ImVec2 middle = canvas.to_window(0.5f, 0.5f);
    draw_list->AddLine(ImVec2(ImFloor(middle.x), canvas.min.y), ImVec2(ImFloor(middle.x), max.y), middle_color);
    draw_list->AddLine(ImVec2(canvas.min.x, ImFloor(middle.y)), ImVec2(max.x, ImFloor(middle.y)), middle_color);

    const ImRect shown = canvas.to_window(rect);
    const size_t drawn_before = std::min(screen.drawn_before, screen.cameras.size());
    for(size_t i = 0; i < drawn_before; ++i)
    {
        draw_viewport_rect_neighbour(draw_list, canvas, screen.cameras[i]);
    }
    draw_list->AddRectFilled(shown.Min, shown.Max, get_viewport_rect_accent(look.is_hovered ? 0.55f : 0.45f));
    for(size_t i = drawn_before; i < screen.cameras.size(); ++i)
    {
        draw_viewport_rect_neighbour(draw_list, canvas, screen.cameras[i]);
    }
    const float line = std::max(1.0f, ImFloor(VIEWPORT_RECT_LINE_EM * ImGui::GetFontSize()));
    draw_list->AddRect(shown.Min, shown.Max, get_viewport_rect_accent(1.0f), 0.0f, 0, line);
    if(look.is_editable && (look.is_hovered || look.is_dragging))
    {
        draw_viewport_rect_handles(draw_list, shown, look.part);
    }
    if(look.is_dragging)
    {
        draw_viewport_rect_drag_marks(draw_list, canvas, rect, screen, drag);
    }

    draw_list->PopClipRect();
    const ImU32 border = look.is_dragging ? get_viewport_rect_accent(1.0f) : ImGui::GetColorU32(ImGuiCol_Border);
    draw_list->AddRect(canvas.min, max, border, rounding);
}

/// One of a Viewport Rect's numbers as its field edits it.
struct viewport_rect_field
{
    float viewport_rect::*member;
    /// The reflected name, for the field's tooltip.
    const char* name;
    const char* format;
};

constexpr std::array<viewport_rect_field, 4> VIEWPORT_RECT_FIELDS{{
    {&viewport_rect::x, "x", "X %.3f"},
    {&viewport_rect::y, "y", "Y %.3f"},
    {&viewport_rect::width, "width", "W %.3f"},
    {&viewport_rect::height, "height", "H %.3f"},
}};

/// The rect's four numbers, on one line or, in a narrow row, two.
auto edit_viewport_rect_numbers(viewport_rect& rect, float row_width) -> inspect_result
{
    inspect_result result{};
    const size_t per_line = row_width >= VIEWPORT_RECT_ONE_LINE_EM * ImGui::GetFontSize() ? 4 : 2;
    for(size_t i = 0; i < VIEWPORT_RECT_FIELDS.size(); ++i)
    {
        const auto& field = VIEWPORT_RECT_FIELDS[i];
        if(i % per_line == 0)
        {
            ImGui::PushMultiItemsWidths(int(per_line), row_width);
        }
        else
        {
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
        }
        ImGui::PushID(field.name);
        if(ImGui::DragFloat("##value",
                            &(rect.*field.member),
                            VIEWPORT_RECT_FIELD_SPEED,
                            0.0f,
                            1.0f,
                            field.format,
                            ImGuiSliderFlags_AlwaysClamp))
        {
            result.changed = true;
            multi_edit::note_drag_change(0.0, 1.0);
        }
        result.edit_finished |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::DrawItemActivityOutline();
        if(!ImGui::IsItemActive())
        {
            ImGui::ItemTooltipEx(
                [&field]()
                {
                    const auto type = entt::resolve<viewport_rect>();
                    const auto tooltip =
                        entt::get_attribute_as<std::string>(type.data(entt::hashed_string{field.name}), "tooltip");
                    ImGui::TextUnformatted(tooltip.c_str());
                });
        }
        ImGui::PopID();
        ImGui::PopItemWidth();
    }
    return result;
}

/// A common layout the presets menu offers, in its group.
struct viewport_rect_preset
{
    const char* group;
    const char* name;
    viewport_rect rect;
};

/// The common layouts of a screen @p aspect wide for each unit of height: corner insets keep the same margin in
/// pixels down as across.
auto make_viewport_rect_presets(float aspect) -> std::array<viewport_rect_preset, 16>
{
    constexpr float third = 1.0f / 3.0f;
    // A corner inset's size as a share of the screen, and its distance from the corner as a share of the width.
    constexpr float inset = 0.3f;
    constexpr float margin_x = 0.025f;
    const float margin_y = std::min(margin_x * aspect, 1.0f - inset);
    const float far_x = 1.0f - inset - margin_x;
    const float far_y = 1.0f - inset - margin_y;
    return {{
        {"Full", "Full Screen", {0.0f, 0.0f, 1.0f, 1.0f}},
        {"Halves", "Left Half", {0.0f, 0.0f, 0.5f, 1.0f}},
        {"Halves", "Right Half", {0.5f, 0.0f, 0.5f, 1.0f}},
        {"Halves", "Top Half", {0.0f, 0.0f, 1.0f, 0.5f}},
        {"Halves", "Bottom Half", {0.0f, 0.5f, 1.0f, 0.5f}},
        {"Thirds", "Left Third", {0.0f, 0.0f, third, 1.0f}},
        {"Thirds", "Middle Third", {third, 0.0f, third, 1.0f}},
        {"Thirds", "Right Third", {2.0f * third, 0.0f, third, 1.0f}},
        {"Quarters", "Top Left Quarter", {0.0f, 0.0f, 0.5f, 0.5f}},
        {"Quarters", "Top Right Quarter", {0.5f, 0.0f, 0.5f, 0.5f}},
        {"Quarters", "Bottom Left Quarter", {0.0f, 0.5f, 0.5f, 0.5f}},
        {"Quarters", "Bottom Right Quarter", {0.5f, 0.5f, 0.5f, 0.5f}},
        {"Insets", "Inset Top Left", {margin_x, margin_y, inset, inset}},
        {"Insets", "Inset Top Right", {far_x, margin_y, inset, inset}},
        {"Insets", "Inset Bottom Left", {margin_x, far_y, inset, inset}},
        {"Insets", "Inset Bottom Right", {far_x, far_y, inset, inset}},
    }};
}

/// Whether @p a and @p b are the same rect, up to what typing a value in its field rounds away.
auto is_same_viewport_rect(const viewport_rect& a, const viewport_rect& b) -> bool
{
    const auto is_near = [](float lhs, float rhs)
    {
        return std::abs(lhs - rhs) <= 1e-3f;
    };
    return is_near(a.x, b.x) && is_near(a.y, b.y) && is_near(a.width, b.width) && is_near(a.height, b.height);
}

/// A layout's tile: a small picture of the screen with the layout's rect, outlined when the rect holds it. Returns
/// whether it was clicked.
auto draw_viewport_rect_preset_tile(const viewport_rect_preset& preset, const ImVec2& picture, bool is_current) -> bool
{
    const ImVec2 padding = ImGui::GetStyle().FramePadding;
    const ImVec2 size(picture.x + 2.0f * padding.y, picture.y + 2.0f * padding.y);
    const bool is_clicked = ImGui::InvisibleButton(preset.name, size);
    const bool is_hovered = ImGui::IsItemHovered();
    ImGui::SetItemTooltipEx("Gives the camera the %s layout.", preset.name);

    auto* draw_list = ImGui::GetWindowDrawList();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const float rounding = ImGui::GetStyle().FrameRounding;
    if(is_hovered)
    {
        draw_list->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBgHovered), rounding);
    }
    if(is_current)
    {
        draw_list->AddRect(min, max, get_viewport_rect_accent(1.0f), rounding);
    }
    const viewport_rect_canvas canvas{ImVec2(min.x + padding.y, min.y + padding.y), picture};
    draw_list->AddRectFilled(canvas.min, canvas.get_max(), ImGui::GetColorU32(ImGuiCol_FrameBg));
    const ImRect shown = canvas.to_window(preset.rect);
    draw_list->AddRectFilled(shown.Min, shown.Max, get_viewport_rect_accent(is_hovered || is_current ? 0.9f : 0.6f));
    draw_list->AddRect(canvas.min, canvas.get_max(), ImGui::GetColorU32(ImGuiCol_Text, 0.35f));
    return is_clicked;
}

/// Where the presets menu was opened this frame, if it was: its top right corner goes there, inside the inspector.
using viewport_rect_presets_anchor = hpp::optional<ImVec2>;

/// Opens the presets menu at @p anchor.
auto open_viewport_rect_presets(const ImVec2& anchor) -> viewport_rect_presets_anchor
{
    ImGui::OpenPopup(VIEWPORT_RECT_PRESETS_POPUP);
    return anchor;
}

/// The presets menu: the common layouts in rows by group, each a tile. Picking one gives @p rect its values.
auto pick_viewport_rect_preset(viewport_rect& rect, float aspect, const viewport_rect_presets_anchor& anchor)
    -> inspect_result
{
    inspect_result result{};
    if(anchor)
    {
        ImGui::SetNextWindowPos(*anchor, ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    }
    if(!ImGui::BeginPopup(VIEWPORT_RECT_PRESETS_POPUP))
    {
        return result;
    }
    const auto presets = make_viewport_rect_presets(aspect);
    float group_width = 0.0f;
    for(const auto& preset : presets)
    {
        group_width = std::max(group_width, ImGui::CalcTextSize(preset.group).x);
    }
    group_width += ImGui::GetStyle().ItemSpacing.x * 2.0f;
    // Each tile's picture keeps the screen's shape inside the same box.
    const float box = VIEWPORT_RECT_TILE_EM * ImGui::GetFontSize();
    const ImVec2 picture = aspect >= 1.0f ? ImVec2(ImFloor(box * std::min(aspect, 2.0f)), box)
                                          : ImVec2(box, ImFloor(box / std::max(aspect, 0.5f)));
    const char* group = nullptr;
    for(const auto& preset : presets)
    {
        if(group == nullptr || std::strcmp(group, preset.group) != 0)
        {
            group = preset.group;
            const ImVec2 row = ImGui::GetCursorScreenPos();
            const float tile_height = picture.y + 2.0f * ImGui::GetStyle().FramePadding.y;
            ImGui::GetWindowDrawList()->AddText(ImVec2(row.x, ImFloor(row.y + (tile_height - ImGui::GetFontSize()) * 0.5f)),
                                                imgui_style::get_muted_text_color_u32(),
                                                group);
            ImGui::SetCursorScreenPos(ImVec2(row.x + group_width, row.y));
        }
        else
        {
            ImGui::SameLine();
        }
        if(draw_viewport_rect_preset_tile(preset, picture, is_same_viewport_rect(rect, preset.rect)))
        {
            rect = preset.rect;
            result.changed = true;
            result.edit_finished = true;
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndPopup();
    return result;
}

/// Under the numbers: the rect's pixels on the Game view's screen when it has a size, and the presets button.
auto draw_viewport_rect_footer(const viewport_rect& rect, const viewport_rect_screen& screen, float row_width)
    -> viewport_rect_presets_anchor
{
    const ImVec2 row = ImGui::GetCursorScreenPos();
    constexpr const char* button = ICON_MDI_VIEW_DASHBOARD_OUTLINE " Presets";
    const float button_width = ImGui::CalcItemSize(button).x;
    const float text_room = row_width - button_width - ImGui::GetStyle().ItemSpacing.x;
    const auto fits = [text_room](const std::string& text)
    {
        return ImGui::CalcTextSize(text.c_str()).x <= text_room;
    };
    if(screen.size.is_valid())
    {
        const auto pixels = rect.to_pixels(screen.size);
        auto text = fmt::format("{} x {} px at {}, {}", pixels.width(), pixels.height(), pixels.left, pixels.top);
        if(!fits(text))
        {
            text = fmt::format("{} x {} px", pixels.width(), pixels.height());
        }
        if(fits(text))
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(imgui_style::get_muted_text_color(), "%s", text.c_str());
            ImGui::SetItemTooltipEx("The rect in pixels of the Game view's %u x %u screen.",
                                    screen.size.width,
                                    screen.size.height);
            ImGui::SameLine();
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(row.x + std::max(0.0f, row_width - button_width), row.y));
    ImGui::BeginDisabled(ImGui::IsReadonly());
    const bool is_pressed = ImGui::Button(button);
    ImGui::EndDisabled();
    ImGui::SetItemTooltipEx("Common layouts: the full screen, a half, a third, a quarter or a corner inset.");
    if(!is_pressed)
    {
        return {};
    }
    return open_viewport_rect_presets(ImGui::GetItemRectMax());
}

/// Whether @p drag runs on the picture's item, just drawn, and takes a part of the rect.
auto is_dragging_viewport_rect(const viewport_rect_drag& drag) -> bool
{
    return ImGui::IsItemActive() && drag.id == ImGui::GetItemID() && drag.part != viewport_rect_parts::none;
}

/// Whether the pointer pressed on the picture went far enough to move the rect.
auto is_moving_viewport_rect() -> bool
{
    return ImGui::IsMouseDragging(ImGuiMouseButton_Left, VIEWPORT_RECT_DRAG_THRESHOLD);
}

/// The picture's item, just drawn: a press takes the part of @p rect under the pointer (@p pointed), and moving the
/// pointer drags it.
auto drag_on_viewport_rect_canvas(viewport_rect& rect,
                                  viewport_rect_drag& drag,
                                  const viewport_rect_canvas& canvas,
                                  const viewport_rect_screen& screen,
                                  std::uint8_t pointed) -> inspect_result
{
    inspect_result result{};
    const ImGuiID id = ImGui::GetItemID();
    if(ImGui::IsItemActivated())
    {
        drag = {};
        drag.id = id;
        drag.part = pointed;
        drag.start = rect;
    }
    if(is_dragging_viewport_rect(drag))
    {
        const ImVec2 moved = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, VIEWPORT_RECT_DRAG_THRESHOLD);
        const auto dragged =
            is_moving_viewport_rect() ? drag_viewport_rect(drag, canvas, screen, moved, !ImGui::GetIO().KeyCtrl) : rect;
        if(dragged != rect)
        {
            rect = dragged;
            result.changed = true;
            ImGui::MarkItemEdited(id);
        }
        ImGui::SetMouseCursor(get_viewport_rect_cursor(drag.part));
    }
    else if(ImGui::IsItemHovered())
    {
        ImGui::SetMouseCursor(get_viewport_rect_cursor(pointed));
    }
    result.edit_finished = ImGui::IsItemDeactivatedAfterEdit();
    if(ImGui::IsItemDeactivated())
    {
        drag = {};
    }
    return result;
}

/// The picture's item, just drawn: its tooltip says what a drag does, and a right-click opens the presets menu.
auto explain_viewport_rect_canvas() -> viewport_rect_presets_anchor
{
    if(!ImGui::IsItemActive())
    {
        ImGui::ItemTooltipEx(
            []()
            {
                ImGui::TextUnformatted("Drag the rect to move it, or drag its edges and corners to size it. Edges snap "
                                       "to the screen's halves, thirds and quarters and to the other cameras' edges. "
                                       "Hold Ctrl to place them freely. Right-click for common layouts.");
            });
    }
    if(!ImGui::IsItemClicked(ImGuiMouseButton_Right))
    {
        return {};
    }
    return open_viewport_rect_presets(ImGui::GetIO().MousePos);
}

/// How the picture draws the edited rect this frame, its item just drawn, with @p pointed the part under the pointer.
auto get_viewport_rect_look(const viewport_rect_drag& drag, std::uint8_t pointed, bool is_editable) -> viewport_rect_look
{
    const bool is_hovered = ImGui::IsItemHovered();
    const bool is_dragging = is_dragging_viewport_rect(drag);
    viewport_rect_look look;
    look.part = is_dragging ? drag.part : (is_hovered ? pointed : viewport_rect_parts::none);
    look.is_hovered = is_hovered || is_dragging;
    look.is_dragging = is_dragging && is_moving_viewport_rect();
    look.is_editable = is_editable;
    return look;
}
} // namespace

auto inspector_camera_component::inspect(rtti::context& ctx,
                                         entt::meta_any& var,
                                         const meta_any_proxy& var_proxy,
                                         const var_info& info,
                                         const entt::meta_custom& custom) -> inspect_result
{
    const auto& data = var.cast<camera_component&>();
    // The scene being edited: the prefab's in prefab mode.
    auto* scn = ctx.get_cached<editing_manager>().get_active_scene(ctx);
    const auto camera = scn != nullptr ? find_camera_entity(*scn, data) : entt::handle{};
    row_notes notes(var.base().data());
    add_target_notes(data, notes);
    add_background_notes(data, notes);
    if(camera)
    {
        add_screen_notes(ctx, *scn, camera, notes);
    }
    notes.draw_summary(var.type());
    // The Viewport Rect's picture shows this camera's scene.
    const inspected_context_scope<inspected_screen_camera> screen_camera(g_inspected_screen_camera, {scn, camera});
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_viewport_rect::inspect(rtti::context& ctx,
                                      entt::meta_any& var,
                                      const meta_any_proxy& var_proxy,
                                      const var_info& info,
                                      const entt::meta_custom& custom) -> inspect_result
{
    auto& rect = var.cast<viewport_rect&>();
    const auto screen = gather_viewport_rect_screen(ctx);
    const float row_width = std::max(1.0f, ImGui::CalcItemWidth());
    const ImVec2 row_start = ImGui::GetCursorScreenPos();
    inspect_result result{};
    viewport_rect_presets_anchor presets;

    ImGui::BeginGroup();
    ImGui::PushID("viewport_rect");

    const auto canvas = place_viewport_rect_canvas(row_start, row_width, screen.aspect);
    const auto pointed =
        info.read_only ? viewport_rect_parts::none : find_viewport_rect_part(canvas, rect, ImGui::GetIO().MousePos);
    ImGui::SetCursorScreenPos(canvas.min);
    ImGui::InvisibleButton("##screen", canvas.size);
    if(!info.read_only)
    {
        result |= drag_on_viewport_rect_canvas(rect, drag_, canvas, screen, pointed);
        presets = explain_viewport_rect_canvas();
    }
    draw_viewport_rect_canvas(ImGui::GetWindowDrawList(),
                              canvas,
                              rect,
                              screen,
                              drag_,
                              get_viewport_rect_look(drag_, pointed, !info.read_only));

    // The numbers and the footer start at the row's left edge, under a picture centered in it.
    ImGui::SetCursorScreenPos(ImVec2(row_start.x, ImGui::GetCursorScreenPos().y));
    result |= edit_viewport_rect_numbers(rect, row_width);
    const auto footer_presets = draw_viewport_rect_footer(rect, screen, row_width);
    result |= pick_viewport_rect_preset(rect, screen.aspect, footer_presets ? footer_presets : presets);

    ImGui::PopID();
    ImGui::EndGroup();
    return result;
}

} // namespace unravel
