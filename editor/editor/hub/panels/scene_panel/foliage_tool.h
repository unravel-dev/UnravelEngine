#pragma once

#include <context/context.hpp>
#include <entt/entity/handle.hpp>
#include <math/math.h>

#include <editor/foliage/foliage_brush.h>
#include <editor/hub/panels/viewport_image.h>
#include <editor/imgui/integration/imgui.h>

namespace unravel
{

class camera;
class camera_component;
class editing_manager;
class foliage_brush_service;

/**
 * @class foliage_tool
 * @brief The Scene view's foliage tool: while one entity with a Foliage component is selected, a card over the view
 * (the modes Select, Paint and Erase, the brush's size and density, and the palette of the component's types as
 * thumbnails to paint or erase with), the brush's ring on the ground, and the strokes a left drag makes
 * (foliage_brush_service). Shift erases while painting; [ and ] resize the brush. With Select, a click on one of its
 * plants selects that plant: the view outlines it, the gizmo moves, turns and scales it, and Delete removes it.
 */
class foliage_tool
{
public:
    /**
     * @brief Reads the mouse over the view's image, the last item drawn, which @p image places: the ring under the
     * mouse and the stroke the left button makes, or with Select a click on a plant. Call before anything else reads
     * the image's clicks; @p is_mouse_taken when another tool (the terrain's) took them already: Select picks nothing.
     * @return Whether the tool takes the mouse: a click then neither selects nor starts a drag selection.
     */
    auto update(rtti::context& ctx, editing_manager& em, const camera_component& view, const viewport_image& image, bool is_mouse_taken) -> bool;

    /// Draws the tool's card in the top left corner of @p area, the part of the view under its toolbar, while one
    /// Foliage entity is selected; its rectangle.
    auto draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& area) -> hpp::optional<ImRect>;

    /**
     * @brief The gizmo of the selected plant, with the view's operation (translate, rotate, a uniform scale) and mode;
     * a drag is one undo step. Call where the view draws its gizmos, with their context set up.
     * @return Whether a plant is selected in edit mode with Select: the entity's gizmo then stays hidden.
     */
    auto manipulate_plant(rtti::context& ctx, editing_manager& em, const camera& camera, const float* snap) -> bool;

    /// Removes the selected plant (the view's Delete) in edit mode with Select; whether one was selected.
    auto delete_selected_plant(rtti::context& ctx, editing_manager& em) -> bool;

    /// The Foliage entity the tool paints: the selected entity when it is one with a Foliage component.
    static auto find_foliage(editing_manager& em) -> entt::handle;

private:
    /// Select, Paint and Erase as one segmented control.
    static void draw_modes(foliage_brush_service& brushes);
    /// The brush's radius, and its density or which types it erases.
    static void draw_brush_settings(foliage_brush_settings& brush);
    /**
     * @brief The palette: the component's types as cards with their plant counts, the chosen ones marked, a search
     * once there are many, and All and None. A click chooses one type, Ctrl+click adds or removes one, and Shift+click
     * chooses the run from the last one clicked. The cards scroll above screen height @p bottom.
     */
    void draw_palette(rtti::context& ctx, entt::handle foliage, foliage_brush_service& brushes, float bottom);
    /// What a click on palette entry @p index does to @p chosen with the keys held; @p shown is the palette's order.
    void choose_type(std::vector<uint16_t>& chosen, const std::vector<uint16_t>& shown, uint16_t index);
    /// What a drag does now, and the counts of plants and cells.
    void draw_footer(rtti::context& ctx, entt::handle foliage, const foliage_brush_service& brushes);
    /// What the folded card's title row says the brush does: its mode, the types it works with and its radius.
    static auto get_summary(entt::handle foliage, const foliage_brush_service& brushes) -> std::string;

    /// The panel's counts: read again only when the store or its content changes, not every frame.
    auto get_stats(rtti::context& ctx, entt::handle foliage) -> const foliage_component_stats&;
    /// With Select, a click on the view: selects the plant of @p foliage under the mouse, when no other surface is
    /// nearer; whether it selected one.
    auto pick_plant(rtti::context& ctx, editing_manager& em, entt::handle foliage, const camera_component& view, const viewport_image& image) -> bool;
    /// Outlines the selected plant of @p foliage: the box of its mesh where @p view draws it.
    void draw_selected_plant(rtti::context& ctx, entt::handle foliage, const camera_component& view, const viewport_image& image);

    bool is_stroking_ = false;
    /// Whether the selected plant's gizmo is being dragged: its edit is open.
    bool is_moving_plant_ = false;
    /// Whether a press picked a plant and the left button is still down: the view's own clicks and drags wait.
    bool is_holding_pick_ = false;
    /// Whether the selected plant's gizmo was being dragged last frame.
    bool is_dragging_plant_ = false;
    /// Ends a plant's gizmo drag: its edit becomes its undo step, and ImGuizmo lets the drag go, so no other gizmo
    /// carries it on.
    void end_plant_drag(rtti::context& ctx);
    /// The plant the gizmo turns, the matrix it turns from the press to the release, and the matrix the plant was last
    /// moved to.
    uint32_t gizmo_plant_ = 0;
    math::mat4 gizmo_matrix_{1.0f};
    math::mat4 applied_matrix_{1.0f};
    /// The plant's matrix when the drag began: what a scale drag measures its uniform scale from.
    math::mat4 drag_start_matrix_{1.0f};
    /// Whether this drag has said already why the store would not move the plant.
    bool is_move_refusal_told_ = false;
    /// The Foliage entity the tool showed last.
    entt::handle shown_foliage_;
    foliage_component_stats stats_;
    const void* stats_store_ = nullptr;
    uint64_t stats_revision_ = 0;
    size_t stats_types_ = 0;
    /// The palette's search.
    ImGuiTextFilter palette_filter_;
    /// The palette entry clicked last: where a Shift+click's run starts.
    uint16_t palette_anchor_ = 0;
    /// The height the card's footer took last frame, kept free under the palette.
    float footer_height_ = 0.0f;
    /// Whether the card is folded to its title row.
    bool is_folded_ = false;
};

} // namespace unravel
