#include "prefilter_pass.h"
#include "pass_helpers.h"
#include <algorithm>
#include <bgfx/bgfx.h>
#include <bx/math.h>
#include <engine/assets/asset_manager.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/render_feature_support.h>
#include <graphics/graphics.h>
#include <logging/logging.h>
namespace unravel
{
namespace
{
/// Threads per group along x and y of cs_prefilter.eshader.
constexpr uint32_t PREFILTER_GROUP_SIZE = 8;
/// Groups along z: one per cube face.
constexpr uint32_t CUBE_FACES = 6;
/// Threads per group along x and y of cs_cube_downsample.eshader.
constexpr uint32_t DOWNSAMPLE_GROUP_SIZE = 8;
/// The image stages of cs_cube_downsample.eshader: the mip it reads and the one it writes.
constexpr uint8_t DOWNSAMPLE_SOURCE_STAGE = 0;
constexpr uint8_t DOWNSAMPLE_TARGET_STAGE = 1;
} // namespace

auto prefilter_pass::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    auto cs = am.get_asset<gfx::shader>("engine:/data/shaders/prefilter/cs_prefilter.eshader");
    cs_.cache_uniforms();
    cs_.program = std::make_unique<gpu_program>(cs);
    auto downsample = am.get_asset<gfx::shader>("engine:/data/shaders/prefilter/cs_cube_downsample.eshader");
    downsample_.cache_uniforms();
    downsample_.program = std::make_unique<gpu_program>(downsample);
    return cs_.program->is_valid();
}

void prefilter_pass::copy_face(const gfx::texture::ptr& face_texture, std::uint8_t face, const gfx::texture::ptr& cube)
{
    APP_SCOPE_PERF("Rendering/Env Blit Pass");
    const auto& ti = cube->info;
    const uint8_t mips = std::min(face_texture->info.numMips, ti.numMips);
    gfx::render_pass pass("Prefilter/Copy Face to Cubemap Pass");
    pass.touch();
    for(uint8_t mip = 0; mip < mips; ++mip)
    {
        const uint16_t dim = std::max<uint16_t>(ti.width >> mip, 1);
        bgfx::blit(pass.id,
                   bgfx::TextureRegion{.handle = cube->native_handle(),
                                       .mip = mip,
                                       .z = face,
                                       .width = dim,
                                       .height = dim,
                                       .depth = 1},
                   bgfx::TextureRegion{.handle = face_texture->native_handle(),
                                       .mip = mip,
                                       .width = dim,
                                       .height = dim,
                                       .depth = 1});
    }
}

auto prefilter_pass::run(const run_params& params) -> gfx::texture::ptr
{
    // The filter needs its compute program and a device that writes RGBA16F cube faces; without either the
    // probe keeps its copied, unfiltered faces instead of a cubemap nothing wrote.
    const bool can_prefilter = get_render_feature_support().is_available(render_feature::reflection_probe_prefilter) &&
                               cs_.program && cs_.program->begin();
    if(params.apply_prefilter && !can_prefilter)
    {
        run_params blit_params = params;
        blit_params.apply_prefilter = false;
        return run_compute(blit_params);
    }
    return run_compute(params);
}

auto prefilter_pass::run_compute(const run_params& params) -> gfx::texture::ptr
{
    const auto& ti = params.capture_cube->info;
    uint8_t max_mips = ti.numMips;
    if(!params.faces_have_mips)
    {
        generate_cube_mips(params.capture_cube, 1);
    }
    if(!params.apply_prefilter)
    {
        copy_cube(params.capture_cube, params.output_cube_prefiltered);
        return params.output_cube_prefiltered;
    }

    // Compute shader prefiltering
    {
        APP_SCOPE_PERF("Rendering/Env Compute Prefilter Pass");

        const auto& input_cube = params.capture_cube;
        const auto& output_cube = params.output_cube_prefiltered;
        uint16_t cube_size = ti.width;

        // Process all mip levels using compute shader
        for(uint8_t mip = 0; mip < max_mips; ++mip)
        {
            gfx::render_pass::push_scope("Prefilter");
            gfx::render_pass::push_scope(fmt::format("MIP {}", mip).c_str());

            uint16_t dim = cube_size >> mip;
            
            gfx::render_pass pass("Prefilter Compute Pass");
            pass.touch();

            // Bind input cubemap
            gfx::set_texture(cs_.s_env, 0, input_cube);

            // Bind output cubemap as 2D array image (all faces at once)
            bgfx::setImage(1, output_cube->native_handle(), mip, bgfx::Access::Write);

            // Set uniforms for this mip level (no face index needed)
            float data[4] = {float(mip), 0.0f, float(cube_size), float(max_mips)};
            gfx::set_uniform(cs_.u_data, data);

            // Every face of this mip level in one dispatch, a face per group along z.
            uint32_t num_groups_x = compute_group_count(dim, PREFILTER_GROUP_SIZE);
            uint32_t num_groups_y = compute_group_count(dim, PREFILTER_GROUP_SIZE);
            uint32_t num_groups_z = CUBE_FACES;

            gfx::dispatch(pass.id, cs_.program->native_handle(), num_groups_x, num_groups_y, num_groups_z);

            cs_.program->end();

            gfx::render_pass::pop_scope();
            gfx::render_pass::pop_scope();
        }
    }

    return params.output_cube_prefiltered;
}

void prefilter_pass::copy_cube(const gfx::texture::ptr& source, const gfx::texture::ptr& target)
{
    APP_SCOPE_PERF("Rendering/Env Blit Pass");
    const auto& ti = target->info;
    const uint8_t mips = std::min(source->info.numMips, ti.numMips);
    gfx::render_pass pass("Prefilter/Copy Cubemap Pass");
    pass.touch();
    for(uint8_t face = 0; face < CUBE_FACES; ++face)
    {
        for(uint8_t mip = 0; mip < mips; ++mip)
        {
            const uint16_t dim = std::max<uint16_t>(ti.width >> mip, 1);
            bgfx::blit(pass.id,
                       bgfx::TextureRegion{.handle = target->native_handle(),
                                           .mip = mip,
                                           .z = face,
                                           .width = dim,
                                           .height = dim,
                                           .depth = 1},
                       bgfx::TextureRegion{.handle = source->native_handle(),
                                           .mip = mip,
                                           .z = face,
                                           .width = dim,
                                           .height = dim,
                                           .depth = 1});
        }
    }
}

void prefilter_pass::generate_cube_mips(const gfx::texture::ptr& cube, std::uint8_t first_mip)
{
    if(first_mip == 0)
    {
        return;
    }
    if(!downsample_.program || !downsample_.program->begin())
    {
        if(!has_reported_missing_downsample_)
        {
            APPLOG_ERROR("Reflection probes: cs_cube_downsample did not load, so their cubemaps have no mips below the "
                         "first and reflect black from rough surfaces.");
            has_reported_missing_downsample_ = true;
        }
        return;
    }
    const auto& ti = cube->info;
    for(uint8_t mip = first_mip; mip < ti.numMips; ++mip)
    {
        const uint16_t size = std::max<uint16_t>(ti.width >> mip, 1);
        gfx::render_pass pass("Prefilter/Cube Mip Pass");
        pass.touch();
        bgfx::setImage(DOWNSAMPLE_SOURCE_STAGE, cube->native_handle(), uint8_t(mip - 1), bgfx::Access::Read);
        bgfx::setImage(DOWNSAMPLE_TARGET_STAGE, cube->native_handle(), mip, bgfx::Access::Write);
        const float data[4] = {float(size), 0.0f, 0.0f, 0.0f};
        gfx::set_uniform(downsample_.u_downsample, data);
        gfx::dispatch(pass.id,
                      downsample_.program->native_handle(),
                      compute_group_count(size, DOWNSAMPLE_GROUP_SIZE),
                      compute_group_count(size, DOWNSAMPLE_GROUP_SIZE),
                      CUBE_FACES);
    }
    downsample_.program->end();
}

} // namespace unravel
