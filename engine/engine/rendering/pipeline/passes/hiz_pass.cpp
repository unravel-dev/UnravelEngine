#include "hiz_pass.h"
#include "pass_helpers.h"
#include <engine/assets/asset_manager.h>
#include <algorithm>
#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <graphics/texture.h>
#include <engine/profiler/profiler.h>

namespace unravel
{
namespace
{
/// Threads per group along each axis of the Hi-Z compute shaders.
constexpr uint32_t HIZ_GROUP_SIZE = 8;
} // namespace

hiz_pass::depth_source::depth_source(const gfx::texture::ptr& depth)
{
    if(depth)
    {
        *this = depth_source(depth->native_handle(), depth->get_size());
    }
}

hiz_pass::depth_source::depth_source(bgfx::TextureHandle depth, const usize32_t& depth_size) : texture(depth), size(depth_size)
{
}

auto hiz_pass::init(rtti::context& ctx) -> bool
{
    // Get the asset manager for loading compute shaders
    auto& am = ctx.get_cached<asset_manager>();

    // Load compute shaders
    auto cs_hiz_generate = am.get_asset<gfx::shader>("engine:/data/shaders/ssr/cs_hiz_generate.eshader");
    auto cs_hiz_downsample = am.get_asset<gfx::shader>("engine:/data/shaders/ssr/cs_hiz_downsample.eshader");

    if (!cs_hiz_generate || !cs_hiz_downsample)
    {
        return false;
    }

    // Cache uniforms using the uniforms_cache pattern
    hiz_generate_.cache_uniforms();
    hiz_generate_farthest_.cache_uniforms();
    hiz_generate_farthest_standard_.cache_uniforms();
    hiz_downsample_.cache_uniforms();
    hiz_downsample_farthest_.cache_uniforms();

    // Create compute programs using gpu_program for compute shaders
    hiz_generate_.program = std::make_shared<gpu_program>(cs_hiz_generate);
    hiz_generate_farthest_.program = std::make_shared<gpu_program>(cs_hiz_downsample, "farthest_depth");
    hiz_generate_farthest_standard_.program = std::make_shared<gpu_program>(cs_hiz_downsample, "farthest_standard_depth", false);
    hiz_downsample_.program = std::make_shared<gpu_program>(cs_hiz_downsample);
    hiz_downsample_farthest_.program = std::make_shared<gpu_program>(cs_hiz_downsample, "farthest");

    // The farthest variants serve the occlusion tests and the GI fog volume's hidden cells, which check run's
    // answer: without it the screen traces' pyramid still builds.
    return hiz_generate_.program->is_valid() && hiz_downsample_.program->is_valid();
}

auto hiz_pass::get_farthest_desc(usize32_t depth_size) -> gfx::texture_desc
{
    return {.size = usize32_t(std::max(depth_size.width / 2, 1u), std::max(depth_size.height / 2, 1u)),
            .format = bgfx::TextureFormat::R32F,
            .flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP,
            .has_mips = true};
}

auto hiz_pass::get_generate(reduction holds) -> hiz_generate_program&
{
    switch(holds)
    {
        case reduction::farthest:
            return hiz_generate_farthest_;
        case reduction::farthest_of_standard_depth:
            return hiz_generate_farthest_standard_;
        default:
            return hiz_generate_;
    }
}

auto hiz_pass::run(gfx::render_view& rview, const run_params& params) -> bool
{
    // Validate input parameters
    const auto& depth_buffer = params.depth_buffer;
    const auto& output_hiz = params.output_hiz;
    if (!bgfx::isValid(depth_buffer.texture) || !output_hiz)
    {
        return false;
    }
    // Without its programs (a device without compute) the pyramid is not written; the pipeline turns its readers
    // off on such a device (render_feature::hiz), so nothing reads the unwritten texture.
    // begin() links a program whose shader loaded after init.
    const bool is_farthest = params.holds != reduction::nearest;
    auto& generate = get_generate(params.holds);
    if(generate.program)
    {
        generate.program->set_wanted(true);
    }
    auto& downsample = is_farthest ? hiz_downsample_farthest_ : hiz_downsample_;
    if(!generate.program || !generate.program->begin() || !downsample.program || !downsample.program->begin())
    {
        return false;
    }
    const auto take_view = [&](size_t step, const char* name)
    {
        return params.views ? (*params.views)[step] : gfx::render_pass(name).id;
    };

    const uint32_t hiz_width = output_hiz->info.width;
    const uint32_t hiz_height = output_hiz->info.height;
    const uint32_t num_mips = output_hiz->info.numMips;

    // 1) Generate Hi-Z mip 0 from depth buffer
    {
        const bgfx::ViewId view = take_view(0, is_farthest ? "Hi-Z/Farthest Generate" : "Hi-Z/Generate Compute Pass");

        // Set input depth texture using gfx utilities
        bgfx::setTexture(0, generate.s_depth->native_handle(), depth_buffer.texture);

        // Set output Hi-Z mip 0 as image
        bgfx::setImage(1, output_hiz->native_handle(), 0, bgfx::Access::Write);

        // Set parameters for the compute shader
        const math::vec4 hiz_params(float(hiz_width), float(hiz_height), float(depth_buffer.size.width), float(depth_buffer.size.height));
        gfx::set_uniform(generate.u_hiz_params, hiz_params);

        // Dispatch compute shader with 8x8 thread groups
        uint32_t num_groups_x = compute_group_count(hiz_width, HIZ_GROUP_SIZE);
        uint32_t num_groups_y = compute_group_count(hiz_height, HIZ_GROUP_SIZE);
        gfx::dispatch(view, generate.program->native_handle(), num_groups_x, num_groups_y, 1);

        generate.program->end();
    }

    // 2) Generate remaining mip levels using compute shaders - optimized batching
    if (num_mips > 1)
    {
        const bgfx::ViewId view = take_view(1, is_farthest ? "Hi-Z/Farthest Downsample" : "Hi-Z/Downsample Compute Pass");

        for (uint32_t mip = 1; mip < num_mips; ++mip)
        {
            // Mip sizes as the texture has them: halved and rounded down, never below 1x1
            const uint32_t current_mip_width = std::max(hiz_width >> mip, 1u);
            const uint32_t current_mip_height = std::max(hiz_height >> mip, 1u);
            const uint32_t input_mip_width = std::max(hiz_width >> (mip - 1u), 1u);
            const uint32_t input_mip_height = std::max(hiz_height >> (mip - 1u), 1u);

            // Input (previous mip level): read-write, as cs_hiz_downsample.eshader declares it. A read-only bind is a
            // shader resource view on D3D11, which the shader's image slot never sees (every mip would read 0), and
            // on D3D12 it would transition the whole texture away from the write of the next mip.
            bgfx::setImage(0, output_hiz->native_handle(), mip - 1, bgfx::Access::ReadWrite);

            // Set output (current mip level) as write-only image
            bgfx::setImage(1, output_hiz->native_handle(), mip, bgfx::Access::Write);

            // Set parameters for the downsampling compute shader
            const math::vec4 hiz_params(static_cast<float>(current_mip_width),
                                        static_cast<float>(current_mip_height),
                                        static_cast<float>(input_mip_width),
                                        static_cast<float>(input_mip_height));
            gfx::set_uniform(downsample.u_hiz_params, hiz_params);

            // Dispatch compute shader with 8x8 thread groups
            uint32_t num_groups_x = compute_group_count(current_mip_width, HIZ_GROUP_SIZE);
            uint32_t num_groups_y = compute_group_count(current_mip_height, HIZ_GROUP_SIZE);
            gfx::dispatch(view, downsample.program->native_handle(), num_groups_x, num_groups_y, 1);
        }

        // End the program once after all dispatches
        downsample.program->end();
    }
    return true;
}

} // namespace unravel
