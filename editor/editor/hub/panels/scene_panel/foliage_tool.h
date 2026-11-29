#pragma once

#include <context/context.hpp>
#include <entt/entity/handle.hpp>
#include <math/math.h>

#include <editor/foliage/foliage_brush.h>
#include <editor/imgui/integration/imgui.h>

namespace unravel
{

class camera;
class editing_manager;
class foliage_brush_service;

/**
 * @class foliage_tool
 * @brief The Scene view's foliage tool: while one entity with a Foliage component is selected, a panel of brushes over
 * the view (Select, Paint, Erase, the brush's size and density, the palette of types to paint with), the brush's ring
 * on the ground, and the strokes a left drag makes (foliage_brush_service). Shift erases while painting; [ and ]
 * resize the brush.
 */
class foliage_tool
{
public:
    /**
     * @brief Reads the mouse over the view's image, the last item drawn, whose rectangle is @p image: the ring under the
     * mouse and the stroke the left button makes. Call before anything else reads the image's clicks.
     * @return Whether the tool takes the mouse: a click then neither selects nor starts a drag selection.
     */
    auto update(rtti::context& ctx, editing_manager& em, const camera& camera, const ImRect& image) -> bool;

    /// Draws the tool's panel in the view's corner while one Foliage entity is selected.
    void draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& view);

private:
    /// The Foliage entity the tool paints: the selected entity when it is one with a Foliage component.
    static auto find_foliage(editing_manager& em) -> entt::handle;
    /// The palette with a box to choose each type to paint with.
    static void draw_palette(entt::handle foliage, foliage_brush_service& brushes);

    /// The panel's counts: read again only when the store or its content changes, not every frame.
    auto get_stats(rtti::context& ctx, entt::handle foliage) -> const foliage_component_stats&;

    bool is_stroking_ = false;
    foliage_component_stats stats_;
    const void* stats_store_ = nullptr;
    uint64_t stats_revision_ = 0;
    size_t stats_types_ = 0;
};

} // namespace unravel
