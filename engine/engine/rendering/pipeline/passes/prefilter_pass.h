#pragma once

#include <bgfx/bgfx.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/gpu_program.h>
#include <graphics/render_pass.h>
#include <graphics/render_view.h>
#include <graphics/texture.h>

namespace unravel
{
/// Copies a probe's captured faces into a cubemap and performs GGX prefiltering on it to produce a filtered cubemap.
class prefilter_pass
{
public:
    struct run_params
    {
        gfx::texture::ptr capture_cube; ///< The six captured faces (copy_face): the prefilter's input.
        bool faces_have_mips = true;    ///< Whether the faces brought their mips; when not, the pass makes them.
        gfx::texture::ptr output_cube_prefiltered; ///< Destination cubemap, filtered or a plain copy of the capture.
        bool apply_prefilter = true;    ///< If false, copies capture_cube's mips to output_cube_prefiltered.
    };

    /// Initialize shaders. Call once after bgfx::init() and asset registration.
    auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Copies @p face_texture's mips into face @p face of @p cube, as many as both have, in a render pass of
     * its own.
     *
     * Record it after the last pass that writes @p face_texture: the device makes the texture's generated mips when
     * a later pass starts, before that pass's copies.
     */
    void copy_face(const gfx::texture::ptr& face_texture, std::uint8_t face, const gfx::texture::ptr& cube);

    /// Execute prefilter, or copy the capture when the device cannot run it. Returns output_cube_prefiltered.
    auto run(const run_params& params) -> gfx::texture::ptr;

    /// Execute prefilter using compute shader. Returns output_cube_prefiltered.
    auto run_compute(const run_params& params) -> gfx::texture::ptr;

private:
    /// Copies every mip of every face of @p source into @p target, a cubemap of the same size.
    void copy_cube(const gfx::texture::ptr& source, const gfx::texture::ptr& target);
    /// Makes mips @p first_mip and below of @p cube, each the box average of the mip above it.
    void generate_cube_mips(const gfx::texture::ptr& cube, std::uint8_t first_mip);

    struct cs_prog : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_env,  "s_env", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_data, "u_data", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr s_env;  ///< samplerCube for environment
        gfx::program::uniform_ptr u_data; ///< vec4: x=mipIdx, y=unused, z=cubeSize, w=numMips
        std::unique_ptr<gpu_program> program;
    } cs_;

    /// Makes a cube mip from the mip above it, for devices that do not generate the faces' mips themselves.
    struct downsample_prog : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_downsample, "u_downsample", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr u_downsample; ///< vec4: x=target mip size
        std::unique_ptr<gpu_program> program;
    } downsample_;

    /// Whether the log already says the downsample program is missing: once, not once per capture.
    bool has_reported_missing_downsample_{};
};

} // namespace unravel
