#pragma once

#include <engine/rendering/debug_draw_list.h>

#include <graphics/frame_buffer.h>
#include <graphics/render_view.h>

#include <cstdint>
#include <memory>
#include <unordered_map>

namespace unravel
{
class camera;
struct font;
struct scaled_font;
struct text_buffer_builder;

/**
 * @brief Draws a debug_draw_list over a camera's finished image.
 *
 * Shapes go through the debug draw encoder with the scene's depth when the view has it (OBUFFER_DEPTH), so a shape
 * that asks for a depth test hides behind geometry; without it every shape is drawn on top. Labels go last, always on
 * top, with the engine's default font at a size that follows the view's height, so captures show them.
 */
class debug_draw_renderer
{
public:
    debug_draw_renderer();
    ~debug_draw_renderer();
    debug_draw_renderer(const debug_draw_renderer&) = delete;
    auto operator=(const debug_draw_renderer&) -> debug_draw_renderer& = delete;

    /**
     * @brief Draws the shapes of @p list that belong to @p scn over what @p cam rendered into @p rview.
     * @param cam The camera the view rendered with: the shapes use its unjittered projection.
     */
    void draw(const debug_draw_list& list, const scene* scn, const camera& cam, const gfx::render_view& rview);

    /// Releases the label font and text buffer; they are made again when labels are drawn.
    void release();

private:
    void draw_shapes(const debug_draw_list& list,
                     const scene* scn,
                     const camera& cam,
                     const gfx::frame_buffer& target,
                     bool has_depth);
    void draw_labels(const debug_draw_list& list, const scene* scn, const camera& cam, const gfx::frame_buffer& target);
    /// The default font at @p pixel_size, or null while it loads.
    auto get_label_font(std::uint32_t pixel_size) -> const scaled_font*;

    std::unique_ptr<text_buffer_builder> label_text_;
    std::shared_ptr<font> label_font_source_;
    std::unordered_map<std::uint32_t, std::shared_ptr<scaled_font>> label_fonts_;
};

} // namespace unravel
