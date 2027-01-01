#include "shader_print.h"
#include "pass_helpers.h"
#include "shader_print_font.h"

#include <engine/assets/asset_manager.h>

#include <graphics/graphics.h>
#include <graphics/render_pass.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace unravel
{
namespace
{

/// The buffer's layout (shader_print.sh): a header ([0] = the symbols printed, [1] = where the next text may start), then four words per symbol.
constexpr uint32_t header_words = 4;
constexpr uint32_t symbol_words = 4;
/// Per symbol, two quads of six vertices: its drop shadow, then its glyph (vs_shader_print.eshader).
constexpr uint32_t vertices_per_symbol = 12;
/// The pen's advance per line in pixels (shader_print.sh SHADER_PRINT_ADVANCE_Y).
constexpr float line_height = 16.0f;
/// The draw's stages (vs_shader_print.eshader, fs_shader_print.eshader).
constexpr uint8_t draw_buffer_stage = 0;
constexpr uint8_t draw_font_stage = 1;
/// A set bit of a glyph row.
constexpr uint8_t glyph_coverage = 255;

/// The glyphs side by side: an R8 texture of glyph_count x 8 by 8 texels.
auto make_font_texture() -> gfx::texture::ptr
{
    using namespace shader_print_font;
    const uint32_t width = glyph_count * glyph_size;
    std::vector<uint8_t> texels(size_t(width) * glyph_size, 0);
    for(uint32_t glyph = 0; glyph < glyph_count; ++glyph)
    {
        for(uint32_t row = 0; row < glyph_size; ++row)
        {
            const uint8_t bits = glyphs[glyph * glyph_size + row];
            for(uint32_t column = 0; column < glyph_size; ++column)
            {
                const bool is_set = ((bits >> (glyph_size - 1u - column)) & 1u) != 0u;
                texels[size_t(row) * width + glyph * glyph_size + column] = is_set ? glyph_coverage : 0;
            }
        }
    }
    return std::make_shared<gfx::texture>(uint16_t(width),
                                          uint16_t(glyph_size),
                                          false,
                                          1,
                                          bgfx::TextureFormat::R8,
                                          BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP,
                                          bgfx::copy(texels.data(), uint32_t(texels.size())));
}

} // namespace

void shader_print::draw_program::cache_uniforms()
{
    cache_uniform(program.get(), u_shader_print, "u_shader_print", bgfx::UniformType::Vec4);
    cache_uniform(program.get(), s_shader_print_font, "s_shader_print_font", bgfx::UniformType::Sampler);
}

shader_print::~shader_print()
{
    if(bgfx::isValid(buffer_))
    {
        bgfx::destroy(buffer_);
    }
}

auto shader_print::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    draw_program_.cache_uniforms();
    auto vs = am.get_asset<gfx::shader>("engine:/data/shaders/shader_print/vs_shader_print.eshader");
    auto fs = am.get_asset<gfx::shader>("engine:/data/shaders/shader_print/fs_shader_print.eshader");
    draw_program_.program = std::make_unique<gpu_program>(vs, fs);
    const bool has_clear = header_clear_.init(ctx);
    return draw_program_.program->is_valid() && has_clear;
}

void shader_print::set_text_uniform()
{
    const math::vec4 print(float(view_size_.width), float(view_size_.height), float(max_symbols), top_);
    gfx::set_uniform(draw_program_.u_shader_print, print);
}

void shader_print::begin_frame(const usize32_t& view_size)
{
    const uint32_t frame = gfx::get_render_frame();
    if(is_open_ && open_frame_ == frame)
    {
        return;
    }
    if(!bgfx::isValid(buffer_))
    {
        buffer_ = bgfx::createDynamicIndexBuffer(header_words + max_symbols * symbol_words,
                                                 BGFX_BUFFER_COMPUTE_READ_WRITE | BGFX_BUFFER_INDEX32);
    }
    // Its own view, ahead of the printers' views: every print of the frame lands in the emptied buffer.
    gfx::render_pass pass("Shader Print Clear");
    header_clear_.dispatch(pass.id, buffer_, 0, header_words);
    is_open_ = header_clear_.is_ready();
    open_frame_ = frame;
    view_size_ = view_size;
    top_ = covered_top_ * float(view_size.height) + line_height;
    most_symbols_ = 0;
}

void shader_print::bind(uint8_t stage, uint32_t most_symbols)
{
    most_symbols_ = (std::min)(most_symbols_ + most_symbols, max_symbols);
    bgfx::setBuffer(stage, buffer_, bgfx::Access::ReadWrite);
    set_text_uniform();
}

void shader_print::draw(const gfx::frame_buffer::ptr& output)
{
    auto& program = draw_program_;
    const bool has_prints = std::exchange(is_open_, false) && open_frame_ == gfx::get_render_frame() && most_symbols_ > 0;
    if(!has_prints || !output || !begin_program(program.program))
    {
        return;
    }
    if(!font_)
    {
        font_ = make_font_texture();
    }
    gfx::render_pass pass("Shader Print");
    pass.bind(output.get());
    bgfx::setBuffer(draw_buffer_stage, buffer_, bgfx::Access::Read);
    gfx::set_texture(program.s_shader_print_font, draw_font_stage, font_);
    set_text_uniform();
    bgfx::setVertexCount(most_symbols_ * vertices_per_symbol);
    // Premultiplied composition over the image; only RGB is written, so the image's alpha stays.
    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA));
    bgfx::submit(pass.id, program.program->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    program.program->end();
}

} // namespace unravel
