#pragma once

#include <engine/rendering/gpu_program.h>
#include <graphics/render_view.h>
#include <engine/rendering/camera.h>
#include <graphics/texture.h>
#include <graphics/render_pass.h>
#include <hpp/optional.hpp>
#include <hpp/small_vector.hpp>
#include <bgfx/bgfx.h>

#include <array>

namespace unravel
{

class hiz_pass
{
public:
    struct run_params
    {
        gfx::texture::ptr depth_buffer;   ///< Source depth buffer
        gfx::texture::ptr output_hiz;     ///< Output Hi-Z texture (must be R32F or R16F format with mips)
        /// Each texel holds the farthest depth under it instead of the nearest: a surface behind it is hidden everywhere
        /// there (occlusion tests), where the nearest is what a marched ray may hit. The output is one of
        /// get_farthest_desc().
        bool farthest = false;
        /// The views to build mip 0 and then the coarser mips in, made earlier so that the views made in between run
        /// after them; without them the pass makes its own.
        hpp::optional<std::array<bgfx::ViewId, 2>> views;
    };

    /// The output with run_params::farthest for a depth buffer of @p depth_size: half its size, rounded down, as if that were a
    /// mip above it. R32F for the depth's precision, a full mip chain, compute-written and read texel by texel.
    static auto get_farthest_desc(usize32_t depth_size) -> gfx::texture_desc;

    /// Must be called once (after bgfx::init() and after `asset_manager` is registered in context).
    auto init(rtti::context& ctx) -> bool;

    /// Executes the Hi-Z generation: generates mip chain from depth buffer using compute shaders
    /// @return Whether it wrote the pyramid: false without an input, an output or the programs.
    auto run(gfx::render_view& rview, const run_params& params) -> bool;

private:
    /// Hi-Z generation compute program using uniforms_cache pattern
    struct hiz_generate_program : uniforms_cache
    {
        gpu_program::ptr program;
        gfx::program::uniform_ptr s_depth;         ///< Input depth texture sampler
        gfx::program::uniform_ptr u_hiz_params;    ///< Hi-Z generation parameters

        void cache_uniforms()
        {
            cache_uniform(program.get(), s_depth, "s_depth", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_hiz_params, "u_hiz_params", bgfx::UniformType::Vec4);
        }
    };

    /// Hi-Z downsampling compute program using uniforms_cache pattern
    struct hiz_downsample_program : uniforms_cache
    {
        gpu_program::ptr program;
        gfx::program::uniform_ptr u_hiz_params;    ///< Hi-Z downsampling parameters

        void cache_uniforms()
        {
            cache_uniform(program.get(), u_hiz_params, "u_hiz_params", bgfx::UniformType::Vec4);
        }
    };

    hiz_generate_program hiz_generate_;     ///< Initial Hi-Z generation compute program
    hiz_generate_program hiz_generate_farthest_; ///< Its counterpart for run_params::farthest
    hiz_downsample_program hiz_downsample_; ///< Hi-Z downsampling compute program
    hiz_downsample_program hiz_downsample_farthest_; ///< Its farthest-depth variant (run_params::farthest)
};

} // namespace unravel 
