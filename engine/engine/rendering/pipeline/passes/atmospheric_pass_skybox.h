#pragma once

#include <engine/rendering/camera.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/pre_exposure.h>

#include <graphics/index_buffer.h>
#include <graphics/render_view.h>
#include <graphics/vertex_buffer.h>
#include <graphics/vertex_decl.h>

namespace unravel
{

class atmospheric_pass_skybox
{
public:
    struct run_params
    {
        asset_handle<gfx::texture> cubemap;
        /// Sky brightness multiplier (1.0 = neutral). Affects visible sky and irradiance.
        float sky_brightness = 1.0f;
        /// The view's pre-exposure, whose CPU share sky_brightness carries already (fs_skybox.eshader).
        pre_exposure_state pre_exposure{};
    };
    bool init(rtti::context& ctx);

    // Run after geometry
    void run(gfx::frame_buffer::ptr target, const camera& cam, gfx::render_view& rview, const run_params& params);

    /**
     * @brief Fills what nothing was drawn over in @p target (the far depth) with @p color, linear light, pre-exposed
     * like the sky by @p pre_exposure: a camera's Background Color.
     */
    void run_color(const gfx::frame_buffer::ptr& target,
                   const camera& cam,
                   const math::vec3& color,
                   const pre_exposure_state& pre_exposure);

private:
    /// Draws the cube into @p target with @p program begun, its values set after the pass's bind.
    void submit_cube(const gfx::render_pass& pass, gpu_program& program);

    struct skybox_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_texCube, "s_texCube", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_sky_brightness, "u_sky_brightness", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr u_texCube;
        gfx::program::uniform_ptr u_sky_brightness;
        std::unique_ptr<gpu_program> program;
    } program_;

    struct color_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), u_background_color, "u_background_color", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr u_background_color;
        std::unique_ptr<gpu_program> program;
    } color_program_;

    // A simple inside-out cube
    std::unique_ptr<gfx::vertex_buffer> vb_;
    std::unique_ptr<gfx::index_buffer> ib_;
};
} // namespace unravel
