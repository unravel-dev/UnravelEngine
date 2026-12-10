#pragma once

#include <context/context.hpp>
#include <math/math.h>

#include <editor/hub/panels/viewport_image.h>
#include <editor/imgui/integration/imgui.h>

#include <hpp/optional.hpp>

namespace unravel
{

class camera;
class editing_manager;
class nav_probe;

/**
 * @class path_probe_tool
 * @brief The Scene view's Path Probe card (nav_probe): its modes Path, Reach and Inspect, the agent type and the areas
 * a probe keeps off, and what the probe measured; and the clicks on the navigation mesh that drive it. Path: a click
 * sets the start, the next ones the end (held, the end follows the mouse), Shift+click moves the start. Reach: a click
 * chooses the point. Inspect: the mouse reads the polygon under it, and a click opens its tile's Tile Stage View.
 */
class path_probe_tool
{
public:
    /**
     * @brief Reads the mouse over the view's image, the last item drawn, which @p image places, while the probe shows.
     * Call before anything else reads the image's clicks; @p is_mouse_taken when another tool took them already.
     * @return Whether the tool takes the mouse: a click then neither selects nor starts a drag selection.
     */
    auto update(rtti::context& ctx, const camera& camera, const viewport_image& image, bool is_mouse_taken) -> bool;

    /// Draws the card in the top left corner of @p area while the probe shows; its rectangle.
    auto draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& area) -> hpp::optional<ImRect>;

private:
    /// Path, Reach and Inspect as one segmented control.
    static void draw_modes(rtti::context& ctx, nav_probe& probe);
    /// The agent type and the areas kept off.
    static void draw_filter(rtti::context& ctx, nav_probe& probe);
    static void draw_path(nav_probe& probe);
    static void draw_reach(rtti::context& ctx, nav_probe& probe);
    static void draw_inspect(rtti::context& ctx, editing_manager& em, nav_probe& probe);
    static void draw_links(rtti::context& ctx, nav_probe& probe);
    /// The Tile Stage View: the tile's build, stage by stage, and its sources.
    static void draw_tile_stages(rtti::context& ctx, editing_manager& em, nav_probe& probe);
    /// What the folded card's title row says.
    static auto get_summary(const nav_probe& probe) -> std::string;

    /// Whether the left button went down on the mesh and is still held: the path's end follows the mouse.
    bool is_dragging_end_ = false;
    bool is_folded_ = false;
};

} // namespace unravel
