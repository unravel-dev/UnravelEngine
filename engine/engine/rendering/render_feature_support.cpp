#include "render_feature_support.h"

#include <bimg/bimg.h>

#include <algorithm>

namespace unravel
{
namespace
{

constexpr std::size_t RENDER_FEATURE_COUNT = static_cast<std::size_t>(render_feature::count);

constexpr image_need GI_IMAGES[] = {
    {bgfx::TextureFormat::RGBA8},
    {bgfx::TextureFormat::RG8},
    {bgfx::TextureFormat::R8},
    {bgfx::TextureFormat::R16},
    {bgfx::TextureFormat::R32F},
    {bgfx::TextureFormat::R32U},
    {bgfx::TextureFormat::RGBA16F},
    {bgfx::TextureFormat::RGBA32F},
    {bgfx::TextureFormat::RG11B10F},
    // The surface cache's direct and indirect atlases: RGBA16F under WebGPU and Metal (gi_surface_cache.cpp).
    {bgfx::TextureFormat::RG11B10F,
     gfx::texture_dimension::two_d,
     image_access::read_write,
     bgfx::TextureFormat::RGBA16F},
    {bgfx::TextureFormat::R32F, gfx::texture_dimension::two_d, image_access::read_write},
    {bgfx::TextureFormat::R8, gfx::texture_dimension::three_d},
    {bgfx::TextureFormat::RGBA16, gfx::texture_dimension::three_d},
    // The foliage canopy volume (foliage_gi_canopy.h).
    {bgfx::TextureFormat::R16, gfx::texture_dimension::three_d},
};
constexpr render_target_need GI_TARGETS[] = {{bgfx::TextureFormat::RGBA8},
                                             {bgfx::TextureFormat::RGBA16F},
                                             {bgfx::TextureFormat::D32F}};
/// The GI's own, the kernel of the ray lists its passes share (tracing/ray_list.h) and the foliage canopy volume its rays
/// pass through (foliage_gi_canopy.h).
constexpr const char* GI_SHADERS[] = {"gi/", "tracing/", "foliage/cs_foliage_gi_canopy"};
constexpr const char* MORPH_SHADERS[] = {"morph/"};
/// The most storage images one GI shader binds, above WebGPU's core 4.
constexpr std::uint8_t GI_STORAGE_TEXTURES_PER_STAGE = 8;

constexpr image_need GI_PAGE_FEEDBACK_IMAGES[] = {{bgfx::TextureFormat::RG32U}};
constexpr render_feature GI_PAGE_FEEDBACK_DEPENDS[] = {render_feature::global_illumination};
constexpr const char* GI_PAGE_FEEDBACK_SHADERS[] = {"gi/cs_gi_feedback_copy"};

constexpr image_need HIZ_IMAGES[] = {
    {bgfx::TextureFormat::R32F},
    {bgfx::TextureFormat::R32F, gfx::texture_dimension::two_d, image_access::read_write},
};
constexpr const char* HIZ_SHADERS[] = {"ssr/cs_hiz_"};

constexpr image_need SSR_IMAGES[] = {{bgfx::TextureFormat::RGBA16F}};
constexpr render_target_need SSR_TARGETS[] = {{bgfx::TextureFormat::RGBA16F}, {bgfx::TextureFormat::R16F}};
constexpr render_feature SCREEN_TRACE_DEPENDS[] = {render_feature::hiz};
constexpr const char* SSR_SHADERS[] = {"ssr/"};

constexpr image_need SSIL_IMAGES[] = {{bgfx::TextureFormat::RGBA16F}, {bgfx::TextureFormat::R16F}};
constexpr render_target_need SSIL_TARGETS[] = {{bgfx::TextureFormat::RGBA16F}, {bgfx::TextureFormat::R16F}};
constexpr const char* SSIL_SHADERS[] = {"ssil/"};

constexpr image_need GTAO_IMAGES[] = {{bgfx::TextureFormat::R32F}, {bgfx::TextureFormat::RGBA8}};
constexpr const char* GTAO_SHADERS[] = {"gtao/"};

constexpr image_need ASSAO_IMAGES[] = {{bgfx::TextureFormat::R16F},
                                       {bgfx::TextureFormat::R8},
                                       {bgfx::TextureFormat::RG8},
                                       {bgfx::TextureFormat::RGBA8}};
constexpr const char* ASSAO_SHADERS[] = {"assao/"};

constexpr image_need AUTO_EXPOSURE_IMAGES[] = {
    {bgfx::TextureFormat::R16F},
    {bgfx::TextureFormat::R32F},
    {bgfx::TextureFormat::RGBA32F},
};
constexpr const char* AUTO_EXPOSURE_SHADERS[] = {"exposure/cs_luminance_histogram", "exposure/cs_histogram_average"};

constexpr image_need LOCAL_EXPOSURE_IMAGES[] = {{bgfx::TextureFormat::R16F}, {bgfx::TextureFormat::RGBA16F}};
constexpr const char* LOCAL_EXPOSURE_SHADERS[] = {"exposure/cs_local_exposure_"};

constexpr image_need PRE_EXPOSURE_IMAGES[] = {{bgfx::TextureFormat::RGBA32F}};
constexpr const char* PRE_EXPOSURE_SHADERS[] = {"exposure/cs_pre_exposure"};

constexpr image_need IRRADIANCE_IMAGES[] = {{bgfx::TextureFormat::RGBA32F}};
constexpr const char* IRRADIANCE_SHADERS[] = {"irradiance/"};

constexpr image_need PREFILTER_IMAGES[] = {{bgfx::TextureFormat::RGBA16F, gfx::texture_dimension::cube}};
constexpr const char* PREFILTER_SHADERS[] = {"prefilter/"};

constexpr image_need FOG_IMAGES[] = {{bgfx::TextureFormat::RGBA16F, gfx::texture_dimension::three_d}};
constexpr const char* FOG_SHADERS[] = {"fog/"};

constexpr render_target_need CLOUD_SHADOW_TARGETS[] = {{bgfx::TextureFormat::R8, 1, true}};

constexpr const char* PARTICLE_SHADERS[] = {"particles/"};
constexpr render_feature PARTICLE_STORAGE_DEPENDS[] = {render_feature::vertex_storage_buffers};
constexpr render_feature PARTICLES_INDIRECT_DEPENDS[] = {render_feature::particle_storage_buffers};

/// Variance (RG32F) and exponential (R32F) shadow maps are blurred and sampled filtered.
constexpr render_target_need SOFT_SHADOW_TARGETS[] = {{.format = bgfx::TextureFormat::RG32F, .needs_filtering = true},
                                                      {.format = bgfx::TextureFormat::R32F, .needs_filtering = true}};

constexpr render_target_need UI_MSAA_TARGETS[] = {{bgfx::TextureFormat::RGBA8, UI_LAYER_MSAA_SAMPLES},
                                                  {bgfx::TextureFormat::D24S8, UI_LAYER_MSAA_SAMPLES}};

constexpr image_need TEMPORAL_PROBE_IMAGES[] = {
    {bgfx::TextureFormat::R32F},
    {bgfx::TextureFormat::RGBA32F, gfx::texture_dimension::two_d, image_access::read_write},
};
constexpr const char* TEMPORAL_PROBE_SHADERS[] = {"taa/cs_temporal_probe"};

constexpr const char* FOLIAGE_CULL_SHADERS[] = {"foliage/cs_foliage_"};
/// The cull reads the foliage store as a storage buffer, as the FOLIAGE vertex shaders do with storage buffers.
constexpr render_feature FOLIAGE_CULL_DEPENDS[] = {render_feature::vertex_storage_buffers};
/// The occlusion kernels test plants against a farthest-depth pyramid the Hi-Z shaders build.
constexpr render_feature FOLIAGE_OCCLUSION_DEPENDS[] = {render_feature::gpu_foliage_culling, render_feature::hiz};
constexpr const char* FOLIAGE_OCCLUSION_SHADERS[] = {"foliage/cs_foliage_occlusion"};
/// The far canopy's map: the crowns' colour and coverage, and their top, cull reach, fade start and max distance.
constexpr image_need FOLIAGE_FAR_CANOPY_IMAGES[] = {{bgfx::TextureFormat::RGBA16F}};
/// The splat reads the foliage store as a storage buffer.
constexpr render_feature FOLIAGE_FAR_CANOPY_DEPENDS[] = {render_feature::vertex_storage_buffers};
constexpr const char* FOLIAGE_FAR_CANOPY_SHADERS[] = {"foliage/cs_foliage_far_canopy"};
/// The terrain sun shadow map, read filtered, and the height grid its sweep starts from, which it reads as a texture:
/// every backend that renders to D16 samples it (core in OpenGL ES 3.0 and WebGL 2, required by Vulkan, WebGPU's
/// depth16unorm, D3D and Metal).
constexpr render_target_need TERRAIN_SUN_SHADOW_TARGETS[] = {{.format = bgfx::TextureFormat::RG16F, .needs_filtering = true},
                                                             {.format = bgfx::TextureFormat::D16}};

constexpr const char* CLUSTER_RENDERING_SHADERS[] = {"clusters/cs_cluster_"};
/// The vertex shaders of the draws read the clusters drawn, their instances and the mesh's vertices.
constexpr render_feature CLUSTER_RENDERING_DEPENDS[] = {render_feature::vertex_storage_buffers};
/// As the plants': against a farthest-depth pyramid.
constexpr render_feature CLUSTER_OCCLUSION_DEPENDS[] = {render_feature::cluster_rendering, render_feature::hiz};
constexpr const char* CLUSTER_OCCLUSION_SHADERS[] = {"clusters/cs_cluster_occlusion"};

/// Every compute binding stage a backend offers (D3D11 at feature level 11_1, D3D12, Vulkan, GL, Metal).
constexpr std::uint8_t ALL_COMPUTE_BINDINGS = 16;

constexpr std::array<render_feature_requirements, RENDER_FEATURE_COUNT> RENDER_FEATURE_REQUIREMENTS = {{
    {.name = "Global illumination",
     .key = "global_illumination",
     .fallback = "Scenes light with their reflection probes and sky only.",
     .needs_compute = true,
     .needs_dispatch_indirect = true,
     .compute_bindings = ALL_COMPUTE_BINDINGS,
     .storage_textures_per_stage = GI_STORAGE_TEXTURES_PER_STAGE,
     .images = GI_IMAGES,
     .render_targets = GI_TARGETS,
     .shader_prefixes = GI_SHADERS},
    {.name = "GI reflection page feedback",
     .key = "gi_page_feedback",
     .fallback = "GI reflections keep their default page resolution.",
     .needs_compute = true,
     .compute_bindings = 3,
     .images = GI_PAGE_FEEDBACK_IMAGES,
     .depends_on = GI_PAGE_FEEDBACK_DEPENDS,
     .shader_prefixes = GI_PAGE_FEEDBACK_SHADERS},
    {.name = "Hierarchical depth",
     .key = "hiz",
     .fallback = "Screen space reflections and indirect lighting turn off.",
     .needs_compute = true,
     .compute_bindings = 2,
     .images = HIZ_IMAGES,
     .shader_prefixes = HIZ_SHADERS},
    {.name = "Screen space reflections",
     .key = "screen_space_reflections",
     .fallback = "Reflections come from reflection probes only.",
     .needs_compute = true,
     .compute_bindings = 4,
     .images = SSR_IMAGES,
     .render_targets = SSR_TARGETS,
     .depends_on = SCREEN_TRACE_DEPENDS,
     .shader_prefixes = SSR_SHADERS},
    {.name = "Screen space indirect lighting",
     .key = "screen_space_indirect_lighting",
     .fallback = "Indirect lighting comes from probes only.",
     .needs_compute = true,
     .compute_bindings = 7,
     .images = SSIL_IMAGES,
     .render_targets = SSIL_TARGETS,
     .depends_on = SCREEN_TRACE_DEPENDS,
     .shader_prefixes = SSIL_SHADERS},
    {.name = "Ground truth ambient occlusion",
     .key = "gtao",
     .fallback = "ASSAO renders the ambient occlusion instead.",
     .fallback_feature = render_feature::assao,
     .needs_compute = true,
     .compute_bindings = 6,
     .images = GTAO_IMAGES,
     .shader_prefixes = GTAO_SHADERS},
    {.name = "Adaptive screen space ambient occlusion",
     .key = "assao",
     .fallback = "Scenes render without screen space ambient occlusion.",
     .needs_compute = true,
     .compute_bindings = 8,
     .images = ASSAO_IMAGES,
     .shader_prefixes = ASSAO_SHADERS},
    {.name = "Auto exposure",
     .key = "auto_exposure",
     .fallback = "Cameras keep a fixed exposure.",
     .needs_compute = true,
     .compute_bindings = 6,
     .images = AUTO_EXPOSURE_IMAGES,
     .shader_prefixes = AUTO_EXPOSURE_SHADERS},
    {.name = "Local exposure",
     .key = "local_exposure",
     .fallback = "Cameras expose the whole image alike.",
     .needs_compute = true,
     .compute_bindings = 2,
     .images = LOCAL_EXPOSURE_IMAGES,
     .shader_prefixes = LOCAL_EXPOSURE_SHADERS},
    {.name = "GPU pre-exposure",
     .key = "gpu_pre_exposure",
     .fallback = "Lighting renders at an exposure of one before the tone mapping.",
     .needs_compute = true,
     .compute_bindings = 3,
     .images = PRE_EXPOSURE_IMAGES,
     .shader_prefixes = PRE_EXPOSURE_SHADERS},
    {.name = "Sky irradiance",
     .key = "irradiance_sh",
     .fallback = "The sky lights scenes with a flat ambient color.",
     .needs_compute = true,
     .compute_bindings = 3,
     .images = IRRADIANCE_IMAGES,
     .shader_prefixes = IRRADIANCE_SHADERS},
    {.name = "Reflection probe filtering",
     .key = "reflection_probe_prefilter",
     .fallback = "Reflection probes keep sharp, unfiltered mips.",
     .needs_compute = true,
     .compute_bindings = 2,
     .images = PREFILTER_IMAGES,
     .shader_prefixes = PREFILTER_SHADERS},
    {.name = "Volumetric fog",
     .key = "volumetric_fog",
     .fallback = "Fog renders without volumetric lighting.",
     .needs_compute = true,
     .compute_bindings = 15,
     .images = FOG_IMAGES,
     .shader_prefixes = FOG_SHADERS},
    {.name = "Cloud shadows",
     .key = "cloud_shadow",
     .fallback = "Clouds cast no shadows.",
     .render_targets = CLOUD_SHADOW_TARGETS},
    {.name = "Vertex storage buffers",
     .key = "vertex_storage_buffers",
     .fallback = "Vertex shaders read bone palettes and particle data from textures.",
     .needs_compute = true,
     .needs_vertex_storage_buffers = true},
    {.name = "Particle storage buffers",
     .key = "particle_storage_buffers",
     .fallback = "Particles read their data from textures, and the CPU writes new particles, culls and sorts them.",
     .needs_compute = true,
     .needs_vertex_storage_buffers = true,
     .compute_bindings = 8,
     .depends_on = PARTICLE_STORAGE_DEPENDS,
     .shader_prefixes = PARTICLE_SHADERS},
    {.name = "GPU particle culling and sorting",
     .key = "gpu_particles_indirect",
     .fallback = "Particles are culled and sorted on the CPU.",
     .needs_compute = true,
     .needs_draw_indirect = true,
     .depends_on = PARTICLES_INDIRECT_DEPENDS},
    {.name = "Particle reactive mask",
     .key = "particle_reactive_mask",
     .fallback = "Temporal anti-aliasing treats particles like the rest of the scene.",
     .needs_blend_independent = true},
    {.name = "Soft shadows",
     .key = "soft_shadows",
     .fallback = "Soft shadows filter with PCF.",
     .render_targets = SOFT_SHADOW_TARGETS},
    {.name = "UI multisampling",
     .key = "ui_msaa",
     .fallback = "UI layers render without multisampling.",
     .render_targets = UI_MSAA_TARGETS},
    {.name = "Temporal stability probe",
     .key = "temporal_probe",
     .fallback = "The temporal stability measurement is not available.",
     .needs_compute = true,
     .compute_bindings = 9,
     .images = TEMPORAL_PROBE_IMAGES,
     .shader_prefixes = TEMPORAL_PROBE_SHADERS},
    {.name = "GPU morph targets",
     .key = "morph_compute",
     .fallback = "Morph targets deform on the CPU, which uploads the vertices they move in every frame their weights "
                 "change.",
     .needs_compute = true,
     .compute_bindings = 4,
     .shader_prefixes = MORPH_SHADERS},
    {.name = "GPU foliage culling",
     .key = "gpu_foliage_culling",
     .fallback = "Foliage is culled and its levels chosen on the CPU, which copies the drawn plants' records every frame.",
     .needs_compute = true,
     .needs_draw_indirect = true,
     .compute_bindings = 6,
     .depends_on = FOLIAGE_CULL_DEPENDS,
     .shader_prefixes = FOLIAGE_CULL_SHADERS},
    {.name = "Foliage occlusion culling",
     .key = "foliage_occlusion",
     .fallback = "Plants hidden behind nearer surfaces are drawn too.",
     .needs_compute = true,
     .needs_dispatch_indirect = true,
     .avoids_tiled_gpus = true,
     .compute_bindings = 8,
     .depends_on = FOLIAGE_OCCLUSION_DEPENDS,
     .shader_prefixes = FOLIAGE_OCCLUSION_SHADERS},
    {.name = "Foliage far canopy",
     .key = "foliage_far_canopy",
     .fallback = "Past where they stop drawing, plants leave the bare terrain.",
     .needs_compute = true,
     .compute_bindings = 5,
     .images = FOLIAGE_FAR_CANOPY_IMAGES,
     .depends_on = FOLIAGE_FAR_CANOPY_DEPENDS,
     .shader_prefixes = FOLIAGE_FAR_CANOPY_SHADERS},
    {.name = "Terrain sun shadows",
     .key = "terrain_sun_shadow",
     .fallback = "Terrains cast no shadow from the sun past its shadow distance.",
     .render_targets = TERRAIN_SUN_SHADOW_TARGETS},
    {.name = "Clusters",
     .key = "cluster_rendering",
     .fallback = "Large meshes are drawn whole, at one level of detail each.",
     .needs_compute = true,
     .needs_draw_indirect = true,
     .needs_dispatch_indirect = true,
     .needs_vertex_storage_buffers = true,
     .compute_bindings = 6,
     .depends_on = CLUSTER_RENDERING_DEPENDS,
     .shader_prefixes = CLUSTER_RENDERING_SHADERS},
    {.name = "Cluster occlusion culling",
     .key = "cluster_occlusion",
     .fallback = "Clusters hidden behind nearer surfaces are drawn too.",
     .needs_compute = true,
     .needs_dispatch_indirect = true,
     .avoids_tiled_gpus = true,
     .compute_bindings = 8,
     .depends_on = CLUSTER_OCCLUSION_DEPENDS,
     .shader_prefixes = CLUSTER_OCCLUSION_SHADERS},
}};

constexpr auto get_render_feature_index(render_feature feature) -> std::size_t
{
    return static_cast<std::size_t>(feature);
}

constexpr auto are_dependencies_listed_first() -> bool
{
    for(std::size_t index = 0; index < RENDER_FEATURE_COUNT; ++index)
    {
        for(const auto dependency : RENDER_FEATURE_REQUIREMENTS[index].depends_on)
        {
            if(get_render_feature_index(dependency) >= index)
            {
                return false;
            }
        }
    }
    return true;
}
static_assert(are_dependencies_listed_first(), "A rendering feature must be listed after the features it depends on.");

auto get_texture_format_name(bgfx::TextureFormat::Enum format) -> std::string
{
    return bimg::getName(static_cast<bimg::TextureFormat::Enum>(format));
}

auto get_texture_dimension_text(gfx::texture_dimension dimension) -> const char*
{
    switch(dimension)
    {
        case gfx::texture_dimension::three_d:
            return "3D ";
        case gfx::texture_dimension::cube:
            return "cube ";
        case gfx::texture_dimension::two_d:
        default:
            return "";
    }
}

auto find_missing_image(const gfx::device_caps& caps, const render_feature_requirements& needs) -> std::string
{
    for(const auto& image : needs.images)
    {
        const auto format = image.get_format(caps.renderer);
        if(image.access == image_access::read_write && !caps.can_read_write_image(format))
        {
            return "This GPU cannot read and write " + get_texture_format_name(format) +
                   " images through one compute binding.";
        }
        if(image.access == image_access::read && !caps.can_read_image(format, image.dimension))
        {
            return "This GPU cannot load " + get_texture_format_name(format) + " " +
                   get_texture_dimension_text(image.dimension) + "images in compute shaders.";
        }
        if(image.access != image_access::read && !caps.can_write_image(format, image.dimension))
        {
            return "This GPU cannot write " + get_texture_format_name(format) + " " +
                   get_texture_dimension_text(image.dimension) + "images from compute shaders.";
        }
    }
    return {};
}

auto find_missing_render_target(const gfx::device_caps& caps, const render_feature_requirements& needs) -> std::string
{
    for(const auto& target : needs.render_targets)
    {
        if(!caps.can_render_to(target.format, target.samples))
        {
            return "This GPU cannot render to " + get_texture_format_name(target.format) + " targets" +
                   (target.samples > 1 ? " with multisampling." : ".");
        }
        if(target.needs_mips && !caps.can_generate_mips(target.format))
        {
            return "This GPU cannot build the mips of " + get_texture_format_name(target.format) + " render targets.";
        }
        if(target.needs_filtering && !caps.can_filter(target.format))
        {
            return "This GPU cannot filter " + get_texture_format_name(target.format) + " textures.";
        }
    }
    return {};
}

auto find_missing_capability(const gfx::device_caps& caps, const render_feature_requirements& needs) -> std::string
{
    if(needs.needs_compute && !caps.has_compute)
    {
        return "This GPU has no compute shaders.";
    }
    if(needs.needs_dispatch_indirect && !caps.has_dispatch_indirect)
    {
        return "This GPU cannot dispatch compute work indirectly.";
    }
    if(needs.needs_draw_indirect && !caps.has_draw_indirect)
    {
        return "This GPU cannot draw indirectly.";
    }
    if(needs.needs_blend_independent && !caps.has_blend_independent)
    {
        return "This GPU cannot blend each render target on its own.";
    }
    if(needs.needs_vertex_storage_buffers && !caps.has_vertex_storage_buffers)
    {
        return "This GPU cannot read storage buffers in vertex shaders.";
    }
    if(needs.avoids_tiled_gpus && caps.renders_in_tiles)
    {
        return "This GPU renders in tiles, so the pass this feature splits in two would store and reload every target.";
    }
    if(needs.compute_bindings > caps.max_compute_bindings)
    {
        return "This GPU binds " + std::to_string(caps.max_compute_bindings) +
               " resources per compute dispatch, and this feature needs " + std::to_string(needs.compute_bindings) +
               ".";
    }
    if(needs.storage_textures_per_stage > caps.max_storage_textures_per_stage)
    {
        return "This GPU binds " + std::to_string(caps.max_storage_textures_per_stage) +
               " storage images per shader stage, and this feature needs " +
               std::to_string(needs.storage_textures_per_stage) + ".";
    }
    std::string missing = find_missing_image(caps, needs);
    if(missing.empty())
    {
        missing = find_missing_render_target(caps, needs);
    }
    return missing;
}

/// The engine's shader assets: the folder of the paths the shader prefixes list, the extension and the file name
/// start of a compute shader.
constexpr hpp::string_view ENGINE_SHADER_FOLDER = "engine:/data/shaders/";
constexpr hpp::string_view SHADER_EXTENSION = ".eshader";
constexpr hpp::string_view COMPUTE_SHADER_FILE_PREFIX = "cs_";

/// The path of the engine compute shader asset @p key under the shader folder without the extension, or empty for
/// any other asset.
auto get_engine_compute_shader(hpp::string_view key) -> hpp::string_view
{
    if(!key.starts_with(ENGINE_SHADER_FOLDER) || !key.ends_with(SHADER_EXTENSION))
    {
        return {};
    }
    key.remove_prefix(ENGINE_SHADER_FOLDER.size());
    key.remove_suffix(SHADER_EXTENSION.size());
    const std::size_t folder_end = key.find_last_of('/');
    const hpp::string_view file_name = folder_end == hpp::string_view::npos ? key : key.substr(folder_end + 1);
    return file_name.starts_with(COMPUTE_SHADER_FILE_PREFIX) ? key : hpp::string_view{};
}

render_feature_support resolved_render_feature_support;
} // namespace

auto image_need::get_format(bgfx::RendererType::Enum renderer) const -> bgfx::TextureFormat::Enum
{
    const bool takes_fallback = read_write_fallback != bgfx::TextureFormat::Count &&
                                !gfx::allows_read_write_format(renderer, format);
    return takes_fallback ? read_write_fallback : format;
}

auto get_render_feature_requirements(render_feature feature) -> const render_feature_requirements&
{
    return RENDER_FEATURE_REQUIREMENTS[get_render_feature_index(feature)];
}

auto find_shader_render_feature(hpp::string_view shader) -> render_feature
{
    render_feature best = render_feature::count;
    std::size_t best_length = 0;
    for(std::size_t index = 0; index < RENDER_FEATURE_COUNT; ++index)
    {
        for(const hpp::string_view prefix : RENDER_FEATURE_REQUIREMENTS[index].shader_prefixes)
        {
            if(prefix.size() > best_length && shader.starts_with(prefix))
            {
                best = static_cast<render_feature>(index);
                best_length = prefix.size();
            }
        }
    }
    return best;
}

auto get_render_feature_key(render_feature feature) -> hpp::string_view
{
    return get_render_feature_requirements(feature).key;
}

auto find_render_feature_by_key(hpp::string_view key) -> render_feature
{
    for(std::size_t index = 0; index < RENDER_FEATURE_COUNT; ++index)
    {
        const auto feature = static_cast<render_feature>(index);
        if(get_render_feature_key(feature) == key)
        {
            return feature;
        }
    }
    return render_feature::count;
}

auto render_feature_support::resolve(const gfx::device_caps& caps) -> render_feature_support
{
    render_feature_support support;
    support.has_compute_ = caps.has_compute;
    for(std::size_t index = 0; index < RENDER_FEATURE_COUNT; ++index)
    {
        const auto& needs = RENDER_FEATURE_REQUIREMENTS[index];
        auto& status = support.statuses_[index];
        const auto unavailable_dependency = std::find_if(needs.depends_on.begin(),
                                                         needs.depends_on.end(),
                                                         [&](render_feature dependency)
                                                         {
                                                             return !support.is_available(dependency);
                                                         });
        const auto key = get_render_feature_key(static_cast<render_feature>(index));
        const bool is_turned_off = std::find(caps.dropped_features.begin(), caps.dropped_features.end(), key) != caps.dropped_features.end();
        if(is_turned_off)
        {
            status.reason = "It is turned off with --gfx-disable.";
        }
        else if(unavailable_dependency != needs.depends_on.end())
        {
            const auto& dependency = get_render_feature_requirements(*unavailable_dependency);
            status.reason = std::string("It depends on ") + dependency.name + ". " +
                            support.get_status(*unavailable_dependency).reason;
        }
        else
        {
            status.reason = find_missing_capability(caps, needs);
        }
        status.is_available = status.reason.empty();
    }
    return support;
}

auto render_feature_support::is_available(render_feature feature) const -> bool
{
    return statuses_[get_render_feature_index(feature)].is_available;
}

auto render_feature_support::get_status(render_feature feature) const -> const render_feature_status&
{
    return statuses_[get_render_feature_index(feature)];
}

auto render_feature_support::runs_shader(hpp::string_view key) const -> bool
{
    const hpp::string_view shader = get_engine_compute_shader(key);
    if(shader.empty())
    {
        return true;
    }
    if(!has_compute_)
    {
        return false;
    }
    const render_feature feature = find_shader_render_feature(shader);
    return feature == render_feature::count || is_available(feature);
}

auto render_feature_support::get_device_limits() const -> feature_limits
{
    feature_limits limits;
    limits.global_illumination = is_available(render_feature::global_illumination);
    limits.screen_space_reflections = is_available(render_feature::screen_space_reflections);
    limits.screen_space_indirect_lighting = is_available(render_feature::screen_space_indirect_lighting);
    limits.ambient_occlusion = is_available(render_feature::gtao) || is_available(render_feature::assao);
    limits.volumetric_fog = is_available(render_feature::volumetric_fog);
    limits.soft_shadows = is_available(render_feature::soft_shadows);
    return limits;
}

auto render_feature_support::get_unavailable_features() const -> std::vector<render_feature>
{
    std::vector<render_feature> features;
    for(std::size_t index = 0; index < RENDER_FEATURE_COUNT; ++index)
    {
        const auto feature = static_cast<render_feature>(index);
        if(!is_available(feature))
        {
            features.push_back(feature);
        }
    }
    return features;
}

auto render_feature_support::describe_unavailable() const -> std::string
{
    std::string text;
    for(const auto feature : get_unavailable_features())
    {
        text += get_hint(feature) + "\n";
    }
    return text;
}

auto render_feature_support::get_hint(render_feature feature) const -> std::string
{
    const auto& status = get_status(feature);
    if(status.is_available)
    {
        return {};
    }
    const auto& needs = get_render_feature_requirements(feature);
    return std::string(needs.name) + " is unavailable on this device. " + status.reason + " " + get_fallback(feature);
}

auto render_feature_support::get_fallback(render_feature feature) const -> const char*
{
    const auto& needs = get_render_feature_requirements(feature);
    const bool is_fallback_unavailable =
        needs.fallback_feature != render_feature::count && !is_available(needs.fallback_feature);
    return is_fallback_unavailable ? get_fallback(needs.fallback_feature) : needs.fallback;
}

auto get_render_feature_support() -> const render_feature_support&
{
    return resolved_render_feature_support;
}

void set_render_feature_support(const render_feature_support& support)
{
    resolved_render_feature_support = support;
}

auto intersect_feature_limits(const feature_limits& lhs, const feature_limits& rhs) -> feature_limits
{
    feature_limits limits;
    limits.global_illumination = lhs.global_illumination && rhs.global_illumination;
    limits.screen_space_reflections = lhs.screen_space_reflections && rhs.screen_space_reflections;
    limits.screen_space_indirect_lighting = lhs.screen_space_indirect_lighting && rhs.screen_space_indirect_lighting;
    limits.ambient_occlusion = lhs.ambient_occlusion && rhs.ambient_occlusion;
    limits.bloom = lhs.bloom && rhs.bloom;
    limits.volumetric_fog = lhs.volumetric_fog && rhs.volumetric_fog;
    limits.max_anti_aliasing = std::min(lhs.max_anti_aliasing, rhs.max_anti_aliasing);
    limits.max_shadow_resolution = std::min(lhs.max_shadow_resolution, rhs.max_shadow_resolution);
    limits.soft_shadows = lhs.soft_shadows && rhs.soft_shadows;
    limits.max_shadow_filtering = std::min(lhs.max_shadow_filtering, rhs.max_shadow_filtering);
    limits.contact_shadows = lhs.contact_shadows && rhs.contact_shadows;
    limits.subsurface = lhs.subsurface && rhs.subsurface;
    limits.volumetric_clouds = lhs.volumetric_clouds && rhs.volumetric_clouds;
    limits.detailed_indirect_lighting = lhs.detailed_indirect_lighting && rhs.detailed_indirect_lighting;
    limits.full_precision_light_targets = lhs.full_precision_light_targets && rhs.full_precision_light_targets;
    limits.max_bloom_mips = std::min(lhs.max_bloom_mips, rhs.max_bloom_mips);
    limits.per_frame_exposure_metering = lhs.per_frame_exposure_metering && rhs.per_frame_exposure_metering;
    limits.max_shadow_cascades = std::min(lhs.max_shadow_cascades, rhs.max_shadow_cascades);
    limits.decals = lhs.decals && rhs.decals;
    limits.decal_surface_channels = lhs.decal_surface_channels && rhs.decal_surface_channels;
    limits.post_process_materials = lhs.post_process_materials && rhs.post_process_materials;
    limits.translucent_scene_color = lhs.translucent_scene_color && rhs.translucent_scene_color;
    limits.translucent_lights = std::min(lhs.translucent_lights, rhs.translucent_lights);
    return limits;
}

} // namespace unravel
