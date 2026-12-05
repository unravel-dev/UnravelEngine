#pragma once

#include <editor/editing/editing_manager.h>
#include <editor/imgui/integration/imgui.h>

#include <entt/entity/handle.hpp>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <cstddef>
#include <functional>
#include <string>

namespace unravel
{

class camera;
class terrain_component;

/**
 * @brief What the Scene view's brush tools share (the terrain tool and the foliage tool): the ray under the mouse, the
 * brush's ring laid on the ground, and [ and ] to resize it.
 */
namespace brush_view
{

/// The farthest a brush finds the ground under the mouse, in metres.
constexpr float MAX_RAY_DISTANCE = 100000.0f;

/// The one entity selected when it has a @p Component; empty for none, for several, or for another kind of selection.
template<typename Component>
auto find_selected(editing_manager& em) -> entt::handle
{
    const auto selections = em.try_get_selections_as<entt::handle>();
    const bool is_one_entity = selections.size() == 1 && selections.front() != nullptr && selections.front()->valid();
    if(!is_one_entity || !selections.front()->template all_of<Component>())
    {
        return {};
    }
    return *selections.front();
}

/// @p point of @p camera's viewport as the point of the image showing it, which a forced render size can scale.
auto viewport_to_image(const camera& camera, const ImRect& image, const math::vec3& point) -> ImVec2;

/// The ray @p camera casts through the mouse over @p image; false when the mouse is off the image.
auto get_mouse_ray(const camera& camera, const ImRect& image, math::vec3& start, math::vec3& direction) -> bool;

/// The world point where a ray from @p start along unit @p direction meets @p terrain; none before its bake or off it.
auto raycast_terrain(const terrain_component& terrain, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>;

/// The nearest point where a ray from @p start along @p direction meets an active, baked terrain of @p registry.
auto raycast_terrains(entt::registry& registry, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>;

/**
 * @brief Draws a ring of @p radius metres around world @p point, each of its points laid on the ground @p ground gives
 * at its x and z (its own height where there is none), into the current window's draw list.
 */
void draw_ring(const camera& camera,
               const ImRect& image,
               const std::function<hpp::optional<float>(const math::vec3&)>& ground,
               const math::vec3& point,
               float radius,
               ImU32 color);

/// Makes @p radius smaller or larger with [ and ], within @p min and @p max.
void resize_with_keys(float& radius, float min, float max);

/// Where a brush tool's card stands: its top left corner and the most height it takes.
struct panel_frame
{
    ImVec2 top_left{};
    float max_height{};

    /// The screen height the card's content ends at, at the latest.
    auto get_content_bottom() const -> float;
};

/**
 * @brief Begins a brush tool's card, in the look of the view's toolbars, in the top left corner of @p area (the part of
 * the view under its toolbar), as tall as its content up to the area's height. Always pair with end_panel(), whatever
 * is returned.
 */
auto begin_panel(const char* id, const ImRect& area, panel_frame& frame) -> bool;
/// Ends the card begin_panel began; its screen rectangle.
auto end_panel() -> ImRect;

/// The width a card takes in a view, its margin included.
auto get_panel_room() -> float;

/**
 * @brief A card's title row: @p icon and @p title in bold and a chevron at its right end; between them what
 * @p get_summary says the brush does while @p is_folded, else @p entity's name unless it is the title. A click on the
 * row folds the card to it, the brush working on as it is, or unfolds it.
 */
void draw_panel_header(const char* icon,
                       const char* title,
                       entt::handle entity,
                       bool& is_folded,
                       const std::function<std::string()>& get_summary);

/// One button of a segmented control: its text, its tooltip and whether it is on.
struct segment
{
    const char* text;
    const char* tooltip;
    bool is_active;
};

/// The height of a card's mode buttons.
auto get_mode_height() -> float;

/**
 * @brief The @p count buttons of @p segments, of equal width on one rounded track across the rest of the line, @p
 * height tall, the ones that are on filled with the theme's accent.
 * @return The index of the button pressed; none without a press.
 */
auto draw_segments(const char* id, const segment* segments, size_t count, float height) -> hpp::optional<size_t>;

/// A row's label in a card's label column; the row's control follows on the same line.
void draw_row_label(const char* label, const char* tooltip);

/// A slider across its row, its label in the card's label column.
void draw_slider_row(const char* label,
                     float* value,
                     float min,
                     float max,
                     const char* format,
                     const char* tooltip,
                     ImGuiSliderFlags flags = ImGuiSliderFlags_None);

/**
 * @brief @p count cards in rows that fill the card's width, scrolling above screen height @p bottom, one row at least.
 * @p draw_card draws the card at @p position, @p width wide (draw_content_card), and returns whether it was pressed.
 * @return The position of the card pressed; none without a press.
 */
auto draw_card_grid(const char* id,
                    size_t count,
                    float bottom,
                    const std::function<bool(size_t position, float width)>& draw_card) -> hpp::optional<size_t>;

} // namespace brush_view
} // namespace unravel
