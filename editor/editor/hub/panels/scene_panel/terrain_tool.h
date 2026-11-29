#pragma once

#include <context/context.hpp>
#include <entt/entity/handle.hpp>
#include <math/math.h>

#include <editor/imgui/integration/imgui.h>

namespace unravel
{

class camera;
class editing_manager;
class terrain_brush_service;
struct terrain_brush_settings;

/**
 * @class terrain_tool
 * @brief The Scene view's terrain tool: while one terrain is selected, a panel of brushes over the view (Select, Paint
 * with the terrain's layers as swatches, the sculpt brushes, and the brush's size, strength and edge), the brush's ring
 * on the ground, and the strokes a left drag makes with it (terrain_brush_service). Shift works a brush the other way,
 * [ and ] resize it.
 */
class terrain_tool
{
public:
    /**
     * @brief Reads the mouse over the view's image, the last item drawn, whose rectangle is @p image: the ring under the
     * mouse and the stroke the left button makes. Call before anything else reads the image's clicks.
     * @return Whether the tool takes the mouse: a click then neither selects nor starts a drag selection.
     */
    auto update(rtti::context& ctx, editing_manager& em, const camera& camera, const ImRect& image) -> bool;

    /// Draws the tool's panel in the view's corner while one terrain is selected.
    void draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& view);

private:
    /// The terrain the tool edits: the selected entity when it is one terrain.
    static auto find_terrain(editing_manager& em) -> entt::handle;

    /// The point of @p terrain under the mouse, along the ray @p camera casts through it; false when it misses.
    auto find_point(const camera& camera, const ImRect& image, entt::handle terrain, math::vec3& point) const -> bool;

    /// Draws the brush's ring around @p point, laid on @p terrain, and a ramp's line while one is laid.
    void draw_ring(const camera& camera, const ImRect& image, entt::handle terrain, const math::vec3& point) const;

    /// Makes @p brush smaller or larger with [ and ].
    static void resize_with_keys(terrain_brush_settings& brush);
    /// The Select and Paint buttons and one a sculpt brush.
    static void draw_mode_buttons(terrain_brush_service& brushes);
    /// The sliders of @p brush: size, strength, edge, and what its mode adds.
    static void draw_brush_settings(terrain_brush_settings& brush);
    /// The terrain's layers as swatches to paint with.
    static void draw_palette(entt::handle terrain, terrain_brush_settings& brush);

    bool is_stroking_ = false;
};

} // namespace unravel
