#include "shadow_resources.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/feature_limits.h>

#include <graphics/graphics.h>

#include <string>

namespace unravel
{
namespace shadow
{

void shadow_uniforms::cache_uniforms()
{
    const auto cache = [this](gfx::program::uniform_ptr& uniform, const std::string& name, bgfx::UniformType::Enum type)
    {
        cache_uniform(nullptr, uniform, name, type);
    };
    cache(u_params0, "u_params0", bgfx::UniformType::Vec4);
    cache(u_params1, "u_params1", bgfx::UniformType::Vec4);
    cache(u_params2, "u_params2", bgfx::UniformType::Vec4);
    cache(u_sm_sampling_params, "u_smSamplingParams", bgfx::UniformType::Vec4);
    cache(u_csm_far_distances, "u_csmFarDistances", bgfx::UniformType::Vec4);
    cache(u_csm_depth_row, "u_csmDepthRow", bgfx::UniformType::Vec4);
    cache(u_shadow_bias_params, "u_shadowBiasParams", bgfx::UniformType::Vec4);
    cache(u_csm_texel_world, "u_csmTexelWorld", bgfx::UniformType::Vec4);
    cache(u_persp_texel_params, "u_perspTexelParams", bgfx::UniformType::Vec4);
    cache(u_shadow_axis_u, "u_shadowAxisU", bgfx::UniformType::Vec4);
    cache(u_shadow_axis_v, "u_shadowAxisV", bgfx::UniformType::Vec4);
    cache(u_light_mtx, "u_lightMtx", bgfx::UniformType::Mat4);
    cache(u_tetra_normals[0], "u_tetraNormalGreen", bgfx::UniformType::Vec4);
    cache(u_tetra_normals[1], "u_tetraNormalYellow", bgfx::UniformType::Vec4);
    cache(u_tetra_normals[2], "u_tetraNormalBlue", bgfx::UniformType::Vec4);
    cache(u_tetra_normals[3], "u_tetraNormalRed", bgfx::UniformType::Vec4);
    cache(u_shadow_atlas_rect, "u_shadowAtlasRect", bgfx::UniformType::Vec4);
    cache(s_static_depth, "s_staticDepth", bgfx::UniformType::Sampler);
    for(std::size_t map = 0; map < MAP_COUNT; ++map)
    {
        const std::string index = std::to_string(map);
        cache(u_shadow_map_matrices[map], "u_shadowMapMtx" + index, bgfx::UniformType::Mat4);
        cache(s_shadow_maps[map], "s_shadowMap" + index, bgfx::UniformType::Sampler);
        cache(s_shadow_depths[map], "s_shadowDepth" + index, bgfx::UniformType::Sampler);
    }
}

shadow_programs::shadow_programs(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();

    // Their programs are made at a caster's first draw, after these uniforms.
    graph_materials.init(am.get_asset<gfx::shader>("engine:/data/shaders/deferred_geom/vs_deferred_geom.eshader"));
    // Before the foliage programs: the GL renderer wires a program's uniforms when it links it.
    foliage_uniforms.create();

    const auto load_program = [&am](const std::string& vs,
                                    const std::string& vs_variant,
                                    const std::string& fs,
                                    const std::string& fs_variant,
                                    bool is_wanted)
    {
        const std::string folder = "engine:/data/shaders/shadowmaps/";
        return std::make_shared<gpu_program>(am.get_asset<gfx::shader>(folder + vs + ".eshader"),
                                             vs_variant,
                                             am.get_asset<gfx::shader>(folder + fs + ".eshader"),
                                             fs_variant,
                                             is_wanted);
    };
    const std::string plain = gfx::shader::DEFAULT_VARIANT;
    stencil_mask = load_program("vs_shadowmaps_color", plain, "fs_shadowmaps_color_black", plain, true);
    restore = load_program("vs_shadowmaps_unpackdepth", plain, "fs_shadowmaps_restore", plain, true);
    draw_depth = load_program("vs_shadowmaps_unpackdepth", plain, "fs_shadowmaps_unpackdepth", plain, false);

    // The soft shadow (VSM) programs wait for a wish (request).
    const auto load_blur = [&](const std::string& vs) -> packed_programs
    {
        return {load_program(vs, plain, "fs_shadowmaps_blur", plain, true),
                load_program(vs, plain, "fs_shadowmaps_blur", "vsm", false)};
    };
    vertical_blur = load_blur("vs_shadowmaps_vblur");
    horizontal_blur = load_blur("vs_shadowmaps_hblur");

    // The casters drawn as the vertex shader variants @p projected and, into a map of linear depth, @p linear.
    const auto load_casters =
        [&](const std::string& projected, const std::string& linear, bool is_wanted) -> caster_programs
    {
        const std::string vs = "packdepth/vs_shadowmaps_packdepth";
        const std::string fs = "packdepth/fs_shadowmaps_packdepth";
        return {packed_programs{load_program(vs, projected, fs, plain, is_wanted),
                                load_program(vs, projected, fs, "vsm", false)},
                packed_programs{load_program(vs, linear, fs, "linear", is_wanted),
                                load_program(vs, linear, fs, "vsm_linear", false)}};
    };
    casters = load_casters(plain, "linear", true);
    casters_skinned = load_casters("skinned", "linear_skinned", true);
    casters_instanced = load_casters("instanced", "linear_instanced", true);
    casters_clustered = load_casters("clustered", "linear_clustered", false);
    casters_skinned_instanced = load_casters("skinned_instanced", "linear_skinned_instanced", false);
    casters_baked_instanced = load_casters("skinned_baked_instanced", "linear_skinned_baked_instanced", true);
    casters_foliage = load_casters("foliage", "linear_foliage", false);
}

void shadow_programs::request(bool allows_soft_shadows, bool has_soft_shadows, bool skinned_batching, bool draws_clusters)
{
    const std::uint32_t frame = gfx::get_render_frame();
    if(frame != frame_)
    {
        last_frame_ = frame_ + 1 == frame ? this_frame_ : wishes{};
        this_frame_ = {};
        frame_ = frame;
    }
    this_frame_.soft_shadows |= allows_soft_shadows && (has_soft_shadows || built_.soft_shadows);
    this_frame_.skinned_batching |= skinned_batching;
    this_frame_.clusters |= draws_clusters;
    apply({this_frame_.soft_shadows || last_frame_.soft_shadows,
           this_frame_.skinned_batching || last_frame_.skinned_batching,
           this_frame_.clusters || last_frame_.clusters});
}

void shadow_programs::apply(const wishes& wanted)
{
    if(wanted == built_)
    {
        return;
    }
    built_ = wanted;
    constexpr auto hard = std::size_t(pack_depth::depth);
    constexpr auto soft = std::size_t(pack_depth::vsm);
    const auto want = [&](caster_programs& programs, bool is_drawn)
    {
        for(auto& packed : programs)
        {
            packed[hard]->set_wanted(is_drawn);
            packed[soft]->set_wanted(is_drawn && wanted.soft_shadows);
        }
    };
    want(casters, true);
    want(casters_skinned, true);
    want(casters_instanced, true);
    want(casters_baked_instanced, true);
    want(casters_skinned_instanced, wanted.skinned_batching);
    want(casters_clustered, wanted.clusters);
    vertical_blur[soft]->set_wanted(wanted.soft_shadows);
    horizontal_blur[soft]->set_wanted(wanted.soft_shadows);
}

gathered_casters::gathered_casters()
    : batches(shadow_uniforms::MAP_COUNT)
    , cluster_batches(shadow_uniforms::MAP_COUNT)
    , skinned_batches(shadow_uniforms::MAP_COUNT)
    , runs(shadow_uniforms::MAP_COUNT)
{
}

void gathered_casters::clear()
{
    for(std::size_t view = 0; view < shadow_uniforms::MAP_COUNT; ++view)
    {
        batches[view].clear();
        cluster_batches[view].clear();
        skinned_batches[view].clear();
        runs[view].clear();
    }
    asked.clear();
    individuals.clear();
    geometry.clear();
    taken.clear();
}

shadow_resources::shadow_resources()
{
    uniforms_.cache_uniforms();
}

auto shadow_resources::get_uniforms() const -> const shadow_uniforms&
{
    return uniforms_;
}

auto shadow_resources::get_programs() -> shadow_programs&
{
    if(!programs_)
    {
        APP_SCOPE_PERF("Rendering/Shadow Programs Init");
        programs_ = std::make_unique<shadow_programs>(engine::context());
    }
    return *programs_;
}

auto shadow_resources::get_casters() -> gathered_casters&
{
    return casters_;
}

void shadow_resources::begin_run(const feature_limits& limits, const casting_lights& lights, const shadow_cluster_run& clusters)
{
    // What the last light left holds on to its meshes.
    casters_.clear();
    if(clusters.store != nullptr && lights.has_any && !cluster_draws_)
    {
        cluster_draws_ = std::make_unique<shadow_cluster_draws>(engine::context());
    }
    if(cluster_draws_)
    {
        cluster_draws_->begin_run(clusters);
    }
    if(!programs_ && !lights.has_any)
    {
        return;
    }
    auto& programs = get_programs();
    programs.request(limits.soft_shadows, lights.has_soft, batch_collector::is_skinned_mesh_batching_enabled(), clusters.store != nullptr);
    programs.graph_materials.release_unused();
}

auto shadow_resources::get_cluster_draws() const -> shadow_cluster_draws*
{
    return cluster_draws_ && cluster_draws_->is_running() ? cluster_draws_.get() : nullptr;
}

void shadow_resources::release_cluster_draws()
{
    cluster_draws_.reset();
}

} // namespace shadow
} // namespace unravel
