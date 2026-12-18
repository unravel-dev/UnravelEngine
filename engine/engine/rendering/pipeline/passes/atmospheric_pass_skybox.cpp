#include "atmospheric_pass_skybox.h"
#include <engine/assets/asset_manager.h>
#include <graphics/render_pass.h>

namespace unravel
{

bool atmospheric_pass_skybox::init(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();

    auto vs_sky = am.get_asset<gfx::shader>("engine:/data/shaders/atmospherics/vs_skybox.eshader");
    auto fs_sky = am.get_asset<gfx::shader>("engine:/data/shaders/atmospherics/fs_skybox.eshader");
    program_.cache_uniforms();
    program_.program = std::make_unique<gpu_program>(vs_sky, fs_sky);
    color_program_.cache_uniforms();
    color_program_.program = std::make_unique<gpu_program>(vs_sky, gfx::shader::DEFAULT_VARIANT, fs_sky, "color");

    if(!program_.program->is_valid() || !color_program_.program->is_valid())
    {
        APPLOG_ERROR("Failed to load skybox program.");
        return false;
    }

    struct pos_vertex
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    // 8 corners
    static pos_vertex s_cubeVertices[] = {
        {-1.0f, 1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f},
        {-1.0f, -1.0f, 1.0f},
        {1.0f, -1.0f, 1.0f},
        {-1.0f, 1.0f, -1.0f},
        {1.0f, 1.0f, -1.0f},
        {-1.0f, -1.0f, -1.0f},
        {1.0f, -1.0f, -1.0f},
    };

    // Indices for an inside-out cube (36 total).
    // clang-format off
    static const uint16_t s_cubeIndices[] = {
        // -Z
        2,1,0,
        2,3,1,
        // +Z
        5,6,4,
        7,6,5,
        // -Y
        2,4,0,
        6,4,2,
        // +Y
        1,5,3,
        3,5,7,
        // -X
        0,4,1,
        1,4,5,
        // +X
        3,7,2,
        2,7,6,
    };
    // clang-format on

    vb_ = std::make_unique<gfx::vertex_buffer>(bgfx::copy(s_cubeVertices, sizeof(s_cubeVertices)),
                                               gfx::pos_vertex::get_layout());

    ib_ = std::make_unique<gfx::index_buffer>(bgfx::copy(s_cubeIndices, sizeof(s_cubeIndices)));

    return true;
}

void atmospheric_pass_skybox::run(gfx::frame_buffer::ptr target,
                                  const camera& cam,
                                  gfx::render_view& rview,
                                  const run_params& params)
{
    if(!program_.program->begin())
    {
        return;
    }

    auto cubemap = params.cubemap.get();

    // 1) Create a pass
    gfx::render_pass pass("Atmospherics/Cubemap Pass");
    pass.bind(target.get());

    // 2) We want to keep the camera's orientation but remove its translation,
    //    so the skybox doesn't move with the camera.
    pass.set_view_proj(cam.get_view_relative(), cam.get_projection());

    // 3) Set up the cubemap
    gfx::set_texture(program_.u_texCube, 0, cubemap);

    float sky_brightness_vec[4] = {params.sky_brightness, 0.0f, 0.0f, 0.0f};
    gfx::set_uniform(program_.u_sky_brightness, sky_brightness_vec);
    params.pre_exposure.bind();

    submit_cube(pass, *program_.program);
}

void atmospheric_pass_skybox::run_color(const gfx::frame_buffer::ptr& target,
                                        const camera& cam,
                                        const math::vec3& color,
                                        const pre_exposure_state& pre_exposure)
{
    if(!color_program_.program->begin())
    {
        return;
    }
    gfx::render_pass pass("Atmospherics/Background Color Pass");
    pass.bind(target.get());
    pass.set_view_proj(cam.get_view_relative(), cam.get_projection());
    const math::vec4 value{color * pre_exposure.value, 1.0f};
    gfx::set_uniform(color_program_.u_background_color, value);
    pre_exposure.bind();
    submit_cube(pass, *color_program_.program);
}

void atmospheric_pass_skybox::submit_cube(const gfx::render_pass& pass, gpu_program& program)
{
    // A nearer-or-equal test against the far-plane clear fills only the background.
    const uint64_t state = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | gfx::depth_test_nearer_or_equal;
    bgfx::setState(state);
    bgfx::setVertexBuffer(0, vb_->native_handle());
    bgfx::setIndexBuffer(ib_->native_handle());
    bgfx::submit(pass.id, program.native_handle());
    program.end();
    bgfx::discard();
}

} // namespace unravel
