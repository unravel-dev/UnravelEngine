#pragma once

#include <engine/rendering/gpu_program.h>
#include <graphics/render_view.h>
#include <engine/rendering/camera.h>
#include <graphics/texture.h>
#include <graphics/render_pass.h>
#include <base/basetypes.hpp>
#include <hpp/optional.hpp>

namespace unravel
{

class blit_pass
{
public:
    /// What a copy does with the source's alpha.
    enum class alpha_mode : uint8_t
    {
        /// Copies it with the colour.
        copy,
        /// Writes alpha 1 whatever the source's alpha holds: light whose alpha carries another pass's data (temporal
        /// AA's), copied into a texture the UI and the editor blend by its alpha.
        opaque,
        /// Blends the source, which holds premultiplied alpha, over the destination instead of overwriting it: a
        /// camera's image with a Transparent background over the screen.
        premultiplied_over,
    };

    struct run_params
    {
        /// The texture copied: a frame buffer's colour texture, or a texture the GPU wrote otherwise (a video's).
        gfx::texture::ptr input;
        gfx::frame_buffer::ptr output;  ///< Optional destination framebuffer. If null, will be created to match input.
        alpha_mode alpha = alpha_mode::copy;
        /// The share of the source in the result, 0 to 1, alpha included: below 1 it is mixed over what the output
        /// holds. A source blended by its own alpha (alpha_mode::premultiplied_over) does not take it.
        float weight = 1.0f;
        /// What the source's colour is multiplied by.
        float color_scale = 1.0f;
        /// Decode the source's display values to linear light, for an sRGB output whose writes encode them back to the
        /// same bytes: a camera's image copied into a Render Texture.
        bool decode_srgb = false;
        /// The pixels of the output the source fills, from its top left; empty: all of it. The rest of the output
        /// keeps what it holds: a camera's image copied into its rect of the screen.
        hpp::optional<urect32_t> output_rect;
    };

    /// Must be called once (after bgfx::init() and after `asset_manager` is registered in context).
    auto init(rtti::context& ctx) -> bool;

    /// Executes the blit: copies `params.input` -> `params.output`. Returns the actual output framebuffer.
    auto run(gfx::render_view& rview, const run_params& params) -> gfx::frame_buffer::ptr;

private:
    struct blit_program : uniforms_cache
    {
        /// Cache the "s_input" sampler uniform from the GPU program
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_input, "s_input", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_blit_params, "u_blit_params", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr s_input;            ///< sampler2D uniform name = "s_input"
        /// x: run_params::color_scale, y: 1 for alpha_mode::opaque.
        gfx::program::uniform_ptr u_blit_params;
        std::unique_ptr<gpu_program> program;         ///< The compiled VS/FS program
        /// The program that decodes sRGB (run_params::decode_srgb).
        std::unique_ptr<gpu_program> decode_program;
    } blit_program_;
};

} // namespace unravel
