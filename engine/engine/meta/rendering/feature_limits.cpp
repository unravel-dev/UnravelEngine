#include "feature_limits.hpp"

#include <engine/rendering/render_feature_support.h>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{
namespace feature_limits_meta
{
/// The hint under an Allowed Features row whose feature the running device does not run.
auto make_device_hint(render_feature feature) -> entt::property_predicate_t<std::string>
{
    return entt::property_predicate<std::string>(
        [feature](const entt::meta_any&) -> std::string
        {
            return get_render_feature_support().get_hint(feature);
        });
}
} // namespace feature_limits_meta

REFLECT(anti_aliasing_limit)
{
    entt::meta_factory<anti_aliasing_limit>{}
        .type("anti_aliasing_limit"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "anti_aliasing_limit"},
            entt::attribute{"pretty_name", "Anti-Aliasing Limit"},
        })
        .data<anti_aliasing_limit::none>("none"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "none"},
            entt::attribute{"pretty_name", "None"},
        })
        .data<anti_aliasing_limit::fxaa>("fxaa"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fxaa"},
            entt::attribute{"pretty_name", "FXAA"},
        })
        .data<anti_aliasing_limit::temporal>("temporal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "temporal"},
            entt::attribute{"pretty_name", "Temporal"},
        });
}

REFLECT(shadow_filtering_limit)
{
    entt::meta_factory<shadow_filtering_limit>{}
        .type("shadow_filtering_limit"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "shadow_filtering_limit"},
            entt::attribute{"pretty_name", "Shadow Filtering Limit"},
        })
        .data<shadow_filtering_limit::hard>("hard"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "hard"},
            entt::attribute{"pretty_name", "Hard"},
        })
        .data<shadow_filtering_limit::pcf_3x3>("pcf_3x3"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pcf_3x3"},
            entt::attribute{"pretty_name", "PCF 3x3"},
        })
        .data<shadow_filtering_limit::pcf>("pcf"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pcf"},
            entt::attribute{"pretty_name", "PCF"},
        });
}

REFLECT(feature_limits)
{
    entt::meta_factory<feature_limits>{}
        .type("feature_limits"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "feature_limits"},
            entt::attribute{"pretty_name", "Allowed Features"},
        })
        .data<&feature_limits::global_illumination>("global_illumination"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "global_illumination"},
            entt::attribute{"pretty_name", "Global Illumination"},
            entt::attribute{"tooltip", "Allow global illumination. When off, scenes are lit by their probes and the sky only."},
            entt::attribute{"hint", feature_limits_meta::make_device_hint(render_feature::global_illumination)},
        })
        .data<&feature_limits::screen_space_reflections>("screen_space_reflections"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "screen_space_reflections"},
            entt::attribute{"pretty_name", "Screen Space Reflections"},
            entt::attribute{"tooltip", "Allow screen space reflections."},
            entt::attribute{"hint", feature_limits_meta::make_device_hint(render_feature::screen_space_reflections)},
        })
        .data<&feature_limits::screen_space_indirect_lighting>("screen_space_indirect_lighting"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "screen_space_indirect_lighting"},
            entt::attribute{"pretty_name", "Screen Space Indirect Lighting"},
            entt::attribute{"tooltip", "Allow screen space indirect lighting."},
            entt::attribute{"hint", feature_limits_meta::make_device_hint(render_feature::screen_space_indirect_lighting)},
        })
        .data<&feature_limits::ambient_occlusion>("ambient_occlusion"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ambient_occlusion"},
            entt::attribute{"pretty_name", "Ambient Occlusion"},
            entt::attribute{"tooltip", "Allow screen space ambient occlusion (GTAO and ASSAO)."},
            entt::attribute{"hint", feature_limits_meta::make_device_hint(render_feature::gtao)},
        })
        .data<&feature_limits::bloom>("bloom"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bloom"},
            entt::attribute{"pretty_name", "Bloom"},
            entt::attribute{"tooltip", "Allow bloom."},
        })
        .data<&feature_limits::volumetric_fog>("volumetric_fog"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "volumetric_fog"},
            entt::attribute{"pretty_name", "Volumetric Fog"},
            entt::attribute{"tooltip", "Allow volumetric fog. When off, fog that asks for it renders without its "
                                       "shadows and light shafts."},
            entt::attribute{"hint", feature_limits_meta::make_device_hint(render_feature::volumetric_fog)},
        })
        .data<&feature_limits::max_anti_aliasing>("max_anti_aliasing"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_anti_aliasing"},
            entt::attribute{"pretty_name", "Max Anti-Aliasing"},
            entt::attribute{"tooltip", "The most expensive anti-aliasing a view may use. With FXAA, views asking for temporal AA get FXAA."},
        })
        .data<&feature_limits::max_shadow_resolution>("max_shadow_resolution"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_shadow_resolution"},
            entt::attribute{"pretty_name", "Max Shadow Resolution"},
            entt::attribute{"tooltip", "The largest shadow map a light may use. Lights asking for larger ones render at this resolution."},
        })
        .data<&feature_limits::soft_shadows>("soft_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "soft_shadows"},
            entt::attribute{"pretty_name", "Soft Shadows"},
            entt::attribute{"tooltip", "Allow soft shadows (PCSS, VSM and ESM). When off, those lights filter their shadows with PCF."},
            entt::attribute{"hint", feature_limits_meta::make_device_hint(render_feature::soft_shadows)},
        })
        .data<&feature_limits::max_shadow_filtering>("max_shadow_filtering"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_shadow_filtering"},
            entt::attribute{"pretty_name", "Max Shadow Filtering"},
            entt::attribute{"tooltip", "The widest shadow filter a light may use. Lights asking for a wider one filter "
                                       "with this one. Hard: one depth comparison per pixel. PCF 3x3: the 3x3 tent, "
                                       "also for soft shadows. PCF: every PCF width, and soft shadows where allowed. "
                                       "Every filter allowed is one more lighting program each device builds when "
                                       "it starts; WebGL 2 takes seconds for each of the wider ones."},
        })
        .data<&feature_limits::contact_shadows>("contact_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "contact_shadows"},
            entt::attribute{"pretty_name", "Contact Shadows"},
            entt::attribute{"tooltip", "Allow contact shadows."},
        })
        .data<&feature_limits::subsurface>("subsurface"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "subsurface"},
            entt::attribute{"pretty_name", "Subsurface"},
            entt::attribute{"tooltip", "Allow subsurface scattering. When off, materials render without their subsurface "
                                       "color, and the lights skip its cost."},
        })
        .data<&feature_limits::volumetric_clouds>("volumetric_clouds"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "volumetric_clouds"},
            entt::attribute{"pretty_name", "Volumetric Clouds"},
            entt::attribute{"tooltip", "Allow volumetric clouds. When off, skies that ask for them render flat clouds, "
                                       "without the raymarch."},
        })
        .data<&feature_limits::decals>("decals"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "decals"},
            entt::attribute{"pretty_name", "Decals"},
            entt::attribute{"tooltip", "Allow decals. When off, Decal components draw nothing."},
        })
        .data<&feature_limits::decal_surface_channels>("decal_surface_channels"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "decal_surface_channels"},
            entt::attribute{"pretty_name", "Decal Normals And Roughness"},
            entt::attribute{"tooltip", "Allow decals to change normals, metallic and roughness. When off, decals lay their "
                                       "colour and emissive alone, in one pass over the G-buffer, which suits phones."},
        })
        .data<&feature_limits::translucent_scene_color>("translucent_scene_color"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "translucent_scene_color"},
            entt::attribute{"pretty_name", "Translucency Scene Color"},
            entt::attribute{"tooltip", "Allow the copy of the lit scene that see-through surfaces read to bend their view "
                                       "(Refraction) or to read it (Scene Texture Scene Color). It is one copy of the view "
                                       "in a frame that draws such a surface. When off, refraction bends nothing and Scene "
                                       "Color reads black."},
        })
        .data<&feature_limits::translucent_lights>("translucent_lights"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "translucent_lights"},
            entt::attribute{"pretty_name", "Translucency Lights"},
            entt::attribute{"min", 0},
            entt::attribute{"max", 4},
            entt::attribute{"tooltip", "The nearby point and spot lights each see-through surface of the translucency pass "
                                       "is lit by, the brightest that reach it, 0 to 4. The sun and the sky light it "
                                       "whatever this is. Each light costs every pixel the surface covers."},
        })
        .data<&feature_limits::post_process_materials>("post_process_materials"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "post_process_materials"},
            entt::attribute{"pretty_name", "Post Process Materials"},
            entt::attribute{"tooltip", "Allow post-process materials. When off, the Post Process Materials of volumes and "
                                       "cameras run none. Each one is a pass over the whole view."},
        })
        .data<&feature_limits::detailed_indirect_lighting>("detailed_indirect_lighting"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "detailed_indirect_lighting"},
            entt::attribute{"pretty_name", "Detailed Indirect Lighting"},
            entt::attribute{"tooltip", "Allow the finest detail of the indirect lighting. When off, views without screen "
                                       "space effects read less of the environment's lighting, at a lower cost per pixel."},
        })
        .data<&feature_limits::full_precision_light_targets>("full_precision_light_targets"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "full_precision_light_targets"},
            entt::attribute{"pretty_name", "Full Precision Light Targets"},
            entt::attribute{"tooltip", "Keep the emissive, the light buffer and bloom in RGBA16F. When off, views without "
                                       "temporal AA, SSR, SSIL or GI use RG11B10F: half the size, and what tile-based "
                                       "GPUs compress, with a slight tint in dark gradients."},
        })
        .data<&feature_limits::max_bloom_mips>("max_bloom_mips"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_bloom_mips"},
            entt::attribute{"pretty_name", "Max Bloom Mips"},
            entt::attribute{"tooltip", "The most mips bloom may use. Each one is two render passes; fewer make the glow "
                                       "tighter."},
            entt::attribute{"min", 2},
            entt::attribute{"max", 10},
        })
        .data<&feature_limits::per_frame_exposure_metering>("per_frame_exposure_metering"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "per_frame_exposure_metering"},
            entt::attribute{"pretty_name", "Per Frame Exposure Metering"},
            entt::attribute{"tooltip", "Meter auto exposure every frame. When off, views meter every few frames and keep "
                                       "adapting every frame from the last measurement."},
        })
        .data<&feature_limits::max_shadow_cascades>("max_shadow_cascades"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_shadow_cascades"},
            entt::attribute{"pretty_name", "Max Shadow Cascades"},
            entt::attribute{"tooltip", "The most cascades a directional light may use. Fewer cover the same distance with "
                                       "less resolution."},
            entt::attribute{"min", 1},
            entt::attribute{"max", 4},
        });
}

SAVE(feature_limits)
{
    try_save(ar, ser20::make_nvp("global_illumination", obj.global_illumination));
    try_save(ar, ser20::make_nvp("screen_space_reflections", obj.screen_space_reflections));
    try_save(ar, ser20::make_nvp("screen_space_indirect_lighting", obj.screen_space_indirect_lighting));
    try_save(ar, ser20::make_nvp("ambient_occlusion", obj.ambient_occlusion));
    try_save(ar, ser20::make_nvp("bloom", obj.bloom));
    try_save(ar, ser20::make_nvp("volumetric_fog", obj.volumetric_fog));
    try_save(ar, ser20::make_nvp("max_anti_aliasing", obj.max_anti_aliasing));
    try_save(ar, ser20::make_nvp("max_shadow_resolution", obj.max_shadow_resolution));
    try_save(ar, ser20::make_nvp("soft_shadows", obj.soft_shadows));
    try_save(ar, ser20::make_nvp("max_shadow_filtering", obj.max_shadow_filtering));
    try_save(ar, ser20::make_nvp("contact_shadows", obj.contact_shadows));
    try_save(ar, ser20::make_nvp("subsurface", obj.subsurface));
    try_save(ar, ser20::make_nvp("volumetric_clouds", obj.volumetric_clouds));
    try_save(ar, ser20::make_nvp("detailed_indirect_lighting", obj.detailed_indirect_lighting));
    try_save(ar, ser20::make_nvp("full_precision_light_targets", obj.full_precision_light_targets));
    try_save(ar, ser20::make_nvp("max_bloom_mips", obj.max_bloom_mips));
    try_save(ar, ser20::make_nvp("per_frame_exposure_metering", obj.per_frame_exposure_metering));
    try_save(ar, ser20::make_nvp("max_shadow_cascades", obj.max_shadow_cascades));
    try_save(ar, ser20::make_nvp("decals", obj.decals));
    try_save(ar, ser20::make_nvp("decal_surface_channels", obj.decal_surface_channels));
    try_save(ar, ser20::make_nvp("post_process_materials", obj.post_process_materials));
    try_save(ar, ser20::make_nvp("translucent_scene_color", obj.translucent_scene_color));
    try_save(ar, ser20::make_nvp("translucent_lights", obj.translucent_lights));
}

SAVE_INSTANTIATE(feature_limits, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(feature_limits, ser20::oarchive_binary_t);

LOAD(feature_limits)
{
    try_load(ar, ser20::make_nvp("global_illumination", obj.global_illumination));
    try_load(ar, ser20::make_nvp("screen_space_reflections", obj.screen_space_reflections));
    try_load(ar, ser20::make_nvp("screen_space_indirect_lighting", obj.screen_space_indirect_lighting));
    try_load(ar, ser20::make_nvp("ambient_occlusion", obj.ambient_occlusion));
    try_load(ar, ser20::make_nvp("bloom", obj.bloom));
    try_load(ar, ser20::make_nvp("volumetric_fog", obj.volumetric_fog));
    try_load(ar, ser20::make_nvp("max_anti_aliasing", obj.max_anti_aliasing));
    try_load(ar, ser20::make_nvp("max_shadow_resolution", obj.max_shadow_resolution));
    try_load(ar, ser20::make_nvp("soft_shadows", obj.soft_shadows));
    try_load(ar, ser20::make_nvp("max_shadow_filtering", obj.max_shadow_filtering));
    try_load(ar, ser20::make_nvp("contact_shadows", obj.contact_shadows));
    try_load(ar, ser20::make_nvp("subsurface", obj.subsurface));
    try_load(ar, ser20::make_nvp("volumetric_clouds", obj.volumetric_clouds));
    try_load(ar, ser20::make_nvp("detailed_indirect_lighting", obj.detailed_indirect_lighting));
    try_load(ar, ser20::make_nvp("full_precision_light_targets", obj.full_precision_light_targets));
    try_load(ar, ser20::make_nvp("max_bloom_mips", obj.max_bloom_mips));
    try_load(ar, ser20::make_nvp("per_frame_exposure_metering", obj.per_frame_exposure_metering));
    try_load(ar, ser20::make_nvp("max_shadow_cascades", obj.max_shadow_cascades));
    try_load(ar, ser20::make_nvp("decals", obj.decals));
    try_load(ar, ser20::make_nvp("decal_surface_channels", obj.decal_surface_channels));
    try_load(ar, ser20::make_nvp("post_process_materials", obj.post_process_materials));
    try_load(ar, ser20::make_nvp("translucent_scene_color", obj.translucent_scene_color));
    try_load(ar, ser20::make_nvp("translucent_lights", obj.translucent_lights));
}

LOAD_INSTANTIATE(feature_limits, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(feature_limits, ser20::iarchive_binary_t);

} // namespace unravel
