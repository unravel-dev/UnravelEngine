#pragma once

#include <context/context.hpp>
#include <entt/entity/handle.hpp>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <editor/hub/panels/viewport_image.h>
#include <editor/imgui/integration/imgui.h>
#include <editor/terrain/terrain_brush.h>

namespace unravel
{

class camera;
class editing_manager;
class terrain_brush_service;
struct terrain_brush_settings;

/**
 * @class terrain_tool
 * @brief The Scene view's terrain tool: while one terrain is selected, a card over the view (Select, Sculpt with its
 * brushes and Paint with the terrain's layers as cards, and the brush's size, strength and edge), the brush's ring on
 * the ground, and the strokes a left drag makes with it (terrain_brush_service). Shift works a brush the other way,
 * [ and ] resize it.
 */
class terrain_tool
{
public:
    /**
     * @brief Reads the mouse over the view's image, the last item drawn, which @p image places: the ring under the
     * mouse and the stroke the left button makes. Call before anything else reads the image's clicks.
     * @return Whether the tool takes the mouse: a click then neither selects nor starts a drag selection.
     */
    auto update(rtti::context& ctx, editing_manager& em, const camera& camera, const viewport_image& image) -> bool;

    /**
     * @brief Draws the tool's card in the top left corner of @p area, the part of the view under its toolbar, while one
     * terrain is selected.
     * @return The card's screen rectangle; none without a card.
     */
    auto draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& area) -> hpp::optional<ImRect>;

private:
    /// The terrain the tool edits: the selected entity when it is one terrain.
    static auto find_terrain(editing_manager& em) -> entt::handle;

    /// The point of @p terrain under the mouse, along the ray @p camera casts through it; false when it misses.
    auto find_point(const camera& camera, const viewport_image& image, entt::handle terrain, math::vec3& point) const -> bool;

    /// Draws the brush's ring around @p point, laid on @p terrain, and a ramp's line while one is laid.
    void draw_ring(const camera& camera, const viewport_image& image, entt::handle terrain, const math::vec3& point) const;

    /// Makes @p brush smaller or larger with [ and ].
    static void resize_with_keys(terrain_brush_settings& brush);
    /// Select, Sculpt and Paint as one control, and the sculpt brushes under it while Sculpt is on.
    void draw_modes(terrain_brush_service& brushes);
    /// The sliders of @p brush: size, strength, edge, and what its mode adds.
    static void draw_brush_settings(terrain_brush_settings& brush);
    /// The terrain's layers as cards of their albedo to paint with, scrolling above screen height @p bottom.
    static void draw_palette(entt::handle terrain, terrain_brush_settings& brush, float bottom);
    /// What a drag does now, and Export Heights.
    void draw_footer(entt::handle terrain, const terrain_brush_settings& brush, bool is_active);
    /// What the folded card's title row says the brush does: its sculpt brush or the layer it paints, and its radius.
    static auto get_summary(entt::handle terrain, const terrain_brush_service& brushes) -> std::string;

    bool is_stroking_ = false;
    /// The sculpt brush Sculpt takes up again: the one used last.
    terrain_brush_mode sculpt_mode_ = terrain_brush_mode::raise;
    /// The height the card's footer took last frame, kept free under the palette.
    float footer_height_ = 0.0f;
    /// Whether the card is folded to its title row.
    bool is_folded_ = false;
};

} // namespace unravel
