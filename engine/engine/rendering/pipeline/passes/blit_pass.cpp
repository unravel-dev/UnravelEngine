#include "blit_pass.h"
#include "pass_helpers.h"
#include <engine/assets/asset_manager.h>
#include <graphics/render_pass.h>
#include <graphics/texture.h>

namespace unravel
{

auto blit_pass::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();

    auto vs_fullscreen = am.get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
    auto fs_blit = am.get_asset<gfx::shader>("engine:/data/shaders/fs_blit.eshader");

    blit_program_.cache_uniforms();
    blit_program_.program = std::make_unique<gpu_program>(vs_fullscreen, "window", fs_blit);
    blit_program_.decode_program = std::make_unique<gpu_program>(vs_fullscreen, "window", fs_blit, "srgb_decode");

    return blit_program_.program->is_valid() && blit_program_.decode_program->is_valid();
}

auto blit_pass::run(gfx::render_view& rview, const run_params& params) -> gfx::frame_buffer::ptr
{
    const auto& input_fb = params.input;
    if(!input_fb)
    {
        return nullptr;
    }
    auto actual_output =
        get_output_frame_buffer(rview, "BLIT_OUTPUT", input_fb, params.output, input_fb->get_texture()->info.format);

    gfx::render_pass pass("Blit/Pass");
    pass.bind(actual_output.get());
    const auto output_size = actual_output->get_size();
    const bool fills_output =
        !params.output_rect || *params.output_rect == urect32_t(0, 0, output_size.width, output_size.height);
    if(!fills_output)
    {
        const auto& rect = *params.output_rect;
        pass.set_view_rect(uint16_t(rect.left), uint16_t(rect.top), uint16_t(rect.width()), uint16_t(rect.height()));
    }
    // A copy that is not blended draws every pixel of the output: a clear instead of a load spares a tile-based GPU
    // reading the old contents. An opaque copy takes its alpha from the clear and writes colour alone.
    const bool blends = params.alpha == alpha_mode::premultiplied_over;
    if(params.alpha == alpha_mode::opaque || (fills_output && !blends))
    {
        pass.clear(BGFX_CLEAR_COLOR, 0x000000ff, 1.0f, 0);
    }

    gpu_program& program = params.decode_srgb ? *blit_program_.decode_program : *blit_program_.program;
    if(!program.begin())
    {
        bgfx::discard();
        return actual_output;
    }
    gfx::set_texture(blit_program_.s_input, 0, input_fb->get_texture());

    auto topology = gfx::clip_quad(1.0f);

    // Render state: write RGB, and A unless the copy is opaque; no depth.
    uint64_t state = topology | BGFX_STATE_WRITE_RGB | (params.alpha == alpha_mode::opaque ? 0 : BGFX_STATE_WRITE_A);
    if(blends)
    {
        state |= BGFX_STATE_BLEND_NORMAL;
    }
    bgfx::setState(state);

    bgfx::submit(pass.id, program.native_handle());

    bgfx::setState(BGFX_STATE_DEFAULT);

    program.end();

    bgfx::discard();

    return actual_output;
}

} // namespace unravel
