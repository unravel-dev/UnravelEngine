#pragma once

#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <graphics/frame_buffer.h>
#include <graphics/texture.h>

#include <bgfx/bgfx.h>

#include <cstdint>
#include <memory>

namespace unravel
{

/**
 * @brief Printing from compute shaders: text a frame's compute shaders write into this view's print buffer
 *        (shader_print/shader_print.sh), drawn over the finished image with an 8x8 font and a drop shadow.
 *
 * Every printer calls begin_frame() before it makes its own view. The first one empties the buffer by a GPU clear in a view of
 * its own (the GPU writes the buffer, so no CPU update may), so that all of them add to one text, which draw() ends. A frame
 * nobody prints in costs nothing: the buffer and the font are made on first use, and draw() draws only after a begin_frame()
 * and a bind() in the same frame.
 */
class shader_print
{
public:
    /// Symbols a frame can print.
    static constexpr uint32_t max_symbols = 4096;

    shader_print() = default;
    ~shader_print();
    shader_print(const shader_print&) = delete;
    auto operator=(const shader_print&) -> shader_print& = delete;

    auto init(rtti::context& ctx) -> bool;

    /// Keeps the text out of the top of the view, where the host shows something over it, such as a toolbar: @p share of the
    /// view's height.
    void set_covered_top(float share)
    {
        covered_top_ = share;
    }

    /// Starts the frame's text over a view of @p view_size pixels, empty, unless another printer has: call it before the pass
    /// that binds the buffer, so its clear runs in an earlier view.
    void begin_frame(const usize32_t& view_size);

    /// Binds the print buffer at @p stage for the compute dispatch that follows (shader_print.sh SHADER_PRINT_STAGE), which
    /// prints no more than @p most_symbols: what the frame's printers print past the sum of theirs is not drawn.
    void bind(uint8_t stage, uint32_t most_symbols = max_symbols);

    /// Draws the frame's text over @p output, and ends it: the next begin_frame() starts another.
    void draw(const gfx::frame_buffer::ptr& output);

private:
    struct draw_program : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_shader_print;
        gfx::program::uniform_ptr s_shader_print_font;
        std::unique_ptr<gpu_program> program;
    };

    /// Sets what both the printers and the draw read of the text.
    void set_text_uniform();

    draw_program draw_program_;
    bgfx::DynamicIndexBufferHandle buffer_{bgfx::kInvalidHandle};
    /// Zeroes the buffer's header (begin_frame).
    buffer_clear header_clear_;
    /// The glyphs side by side (shader_print_font), made on the first draw.
    gfx::texture::ptr font_;
    /// Whether a text was started and not drawn yet, its render frame, the view it is printed over, and the most symbols its
    /// printers print.
    bool is_open_ = false;
    uint32_t open_frame_ = 0;
    usize32_t view_size_{};
    /// Where the first line may start at the highest, in pixels from the top of the view.
    float top_ = 0.0f;
    float covered_top_ = 0.0f;
    uint32_t most_symbols_ = 0;
};

} // namespace unravel
