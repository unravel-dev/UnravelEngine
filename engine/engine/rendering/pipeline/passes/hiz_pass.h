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
    /// A depth to read, which need not be a texture of the engine's own.
    struct depth_source
    {
        depth_source() = default;
        depth_source(const gfx::texture::ptr& depth);
        depth_source(bgfx::TextureHandle depth, const usize32_t& depth_size);

        bgfx::TextureHandle texture{bgfx::kInvalidHandle};
        usize32_t size;
    };

    /// What each texel of the pyramid holds.
    enum class reduction : uint8_t
    {
        /// The nearest depth under it: what a marched ray may hit.
        nearest,
        /// The farthest depth under it: a surface behind it is hidden everywhere there (occlusion tests). The output is one of
        /// get_farthest_desc().
        farthest,
        /// The same of a depth that is not reversed, a shadow map's, as if it were.
        farthest_of_standard_depth,
    };

    struct run_params
    {
        depth_source depth_buffer;        ///< Source depth buffer
        gfx::texture::ptr output_hiz;     ///< Output Hi-Z texture (must be R32F or R16F format with mips)
        reduction holds = reduction::nearest;
        /// The views to build mip 0 and then the coarser mips in, made earlier so that the views made in between run
        /// after them, which may be one twice; without them the pass makes its own.
        hpp::optional<std::array<bgfx::ViewId, 2>> views;
    };

    /// The output that holds the farthest depths of a depth buffer of @p depth_size: half its size, rounded down, as if that were a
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

    /// What builds mip 0 of a pyramid that holds @p holds.
    auto get_generate(reduction holds) -> hiz_generate_program&;

    hiz_generate_program hiz_generate_;     ///< Initial Hi-Z generation compute program
    hiz_generate_program hiz_generate_farthest_; ///< Its counterpart for reduction::farthest
    hiz_generate_program hiz_generate_farthest_standard_; ///< And for reduction::farthest_of_standard_depth; built when first used
    hiz_downsample_program hiz_downsample_; ///< Hi-Z downsampling compute program
    hiz_downsample_program hiz_downsample_farthest_; ///< Its counterpart for the farthest depths
};

} // namespace unravel 
