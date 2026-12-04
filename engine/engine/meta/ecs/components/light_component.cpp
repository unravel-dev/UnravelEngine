#include "light_component.hpp"

#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/rendering/light.hpp>
#include <engine/meta/assets/asset_handle.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{
REFLECT(light_component)
{
    entt::meta_factory<light_component>{}
        .type("light_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "light_component"},
            entt::attribute{"category", "Lighting"},
            entt::attribute{"pretty_name", "Light"},
        })
        .func<&component_meta<light_component>::exists>("component_exists"_hs)
        .func<&component_meta<light_component>::add>("component_add"_hs)
        .func<&component_meta<light_component>::save>("component_save"_hs)
        .func<&component_meta<light_component>::load>("component_load"_hs)
        .func<&component_meta<light_component>::remove>("component_remove"_hs)
        .data<&light_component::set_enabled, &light_component::is_enabled>("enabled"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "enabled"},
            entt::attribute{"pretty_name", "Enabled"},
            entt::attribute{"tooltip", "Does the light shine? Off renders no light, no shadows and no global illumination from it, without deactivating the entity."},
        })
        .data<&light_component::set_light, &light_component::get_light>("light"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "light"},
            entt::attribute{"pretty_name", "Light"},
            entt::attribute{"flattable", true}
        });
}

SAVE(light_component)
{
    try_save(ar, ser20::make_nvp("enabled", obj.is_enabled()));
    try_save(ar, ser20::make_nvp("light", obj.get_light()));
}
SAVE_INSTANTIATE(light_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light_component, ser20::oarchive_binary_t);

LOAD(light_component)
{
    // Seeded from the current value and applied only if the document carried one. A record
    // may legitimately omit this: a suppressed prefab override, or a sparse instance diff
    // that only carries the properties the user changed. Loading into a default-constructed
    // local and applying it regardless turned "not mentioned" into "reset to default".
    bool is_enabled = obj.is_enabled();
    if(try_load(ar, ser20::make_nvp("enabled", is_enabled)))
    {
        obj.set_enabled(is_enabled);
    }
    light l = obj.get_light();
    if(try_load(ar, ser20::make_nvp("light", l)))
    {
        obj.set_light(l);
    }
}
LOAD_INSTANTIATE(light_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(light_component, ser20::iarchive_binary_t);

REFLECT(skylight_component)
{            
    auto skybox_predicate_entt = entt::property_predicate<bool>([](const entt::meta_any& obj)
    {
        auto data = obj.try_cast<skylight_component>();
        return data->get_mode() == skylight_component::sky_mode::skybox;
    });


    auto dynamic_sky_predicate_entt = entt::property_predicate<bool>([](const entt::meta_any& obj)
    {
        auto data = obj.try_cast<skylight_component>();
        return data->get_mode() != skylight_component::sky_mode::skybox;
    });

    auto perez_predicate_entt = entt::property_predicate<bool>([](const entt::meta_any& obj)
    {
        auto data = obj.try_cast<skylight_component>();
        return data->get_mode() == skylight_component::sky_mode::perez;
    });

    auto clouds_enabled_predicate_entt = entt::property_predicate<bool>([](const entt::meta_any& obj)
    {
        auto data = obj.try_cast<skylight_component>();
        return data->get_mode() != skylight_component::sky_mode::skybox
            && data->get_cloud_mode() != skylight_component::cloud_mode::none;
    });

    // Register skylight_component::sky_mode enum with entt
    entt::meta_factory<skylight_component::sky_mode>{}
        .type("sky_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sky_mode"},
            entt::attribute{"pretty_name", "Sky Mode"},
        })
        // .data<skylight_component::sky_mode::reserved_0>("reserved_0"_hs)
        // .custom<entt::attributes>(entt::attributes{
        //     entt::attribute{"name", "standard"},
        //     entt::attribute{"pretty_name", "Standard"},
        // })
        .data<skylight_component::sky_mode::perez>("perez"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "perez"},
            entt::attribute{"pretty_name", "Perez"},
        })
        .data<skylight_component::sky_mode::skybox>("skybox"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "skybox"},
            entt::attribute{"pretty_name", "Skybox"},
        });

    // Register skylight_component::irradiance_quality enum with entt
    entt::meta_factory<skylight_component::irradiance_quality>{}
        .type("irradiance_quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "irradiance_quality"},
            entt::attribute{"pretty_name", "Irradiance Quality"},
        })
        .data<skylight_component::irradiance_quality::flat>("flat"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "flat"},
            entt::attribute{"pretty_name", "Flat"},
            entt::attribute{"tooltip", "Flat ambient (L0 only): same color for every surface normal."},
        })
        .data<skylight_component::irradiance_quality::directional>("directional"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "directional"},
            entt::attribute{"pretty_name", "Directional"},
            entt::attribute{"tooltip", "Directional ambient (L0-L2 spherical harmonics): varies with the surface normal."},
        });

    entt::meta_factory<skylight_component::cloud_mode>{}
        .type("cloud_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_mode"},
            entt::attribute{"pretty_name", "Cloud Mode"},
        })
        .data<skylight_component::cloud_mode::none>("none"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "none"},
            entt::attribute{"pretty_name", "None"},
            entt::attribute{"tooltip", "No clouds rendered."},
        })
        .data<skylight_component::cloud_mode::flat>("flat"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "flat"},
            entt::attribute{"pretty_name", "Flat"},
            entt::attribute{"tooltip", "Flat projected clouds. Cheap single-sample scattering on a dome plane."},
        })
        .data<skylight_component::cloud_mode::volumetric>("volumetric"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "volumetric"},
            entt::attribute{"pretty_name", "Volumetric"},
            entt::attribute{"tooltip", "Volumetric raymarched clouds. Full scattering at half resolution with temporal blending."},
        });

    // Register skylight_component class with entt
    entt::meta_factory<skylight_component>{}
        .type("skylight_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "skylight_component"},
            entt::attribute{"category", "Lighting"},
            entt::attribute{"pretty_name", "Skylight"},
        })
        .func<&component_meta<skylight_component>::exists>("component_exists"_hs)
        .func<&component_meta<skylight_component>::add>("component_add"_hs)
        .func<&component_meta<skylight_component>::save>("component_save"_hs)
        .func<&component_meta<skylight_component>::load>("component_load"_hs)
        .func<&component_meta<skylight_component>::remove>("component_remove"_hs)
        .data<&skylight_component::set_mode, &skylight_component::get_mode>("mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mode"},
            entt::attribute{"pretty_name", "Mode"},
        })
        .data<&skylight_component::set_atmosphere_sun, &skylight_component::get_atmosphere_sun>("atmosphere_sun"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "atmosphere_sun"},
            entt::attribute{"pretty_name", "Atmosphere Sun"},
            entt::attribute{"tooltip", "The directional light on this entity is the sky's sun: its light is tinted by the "
                                       "atmosphere it crosses (warm by day, red and dim at the horizon), and its "
                                       "intensity is the illuminance outside the atmosphere."},
            entt::attribute{"predicate", perez_predicate_entt},
        })
        .data<&skylight_component::set_sky_brightness, &skylight_component::get_sky_brightness>("sky_brightness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sky_brightness"},
            entt::attribute{"pretty_name", "Sky Brightness"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 4.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "Brightness multiplier for sky and irradiance (1.0 = neutral)."},
        })
        .data<&skylight_component::set_turbidity, &skylight_component::get_turbidity>("turbidity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "turbidity"},
            entt::attribute{"pretty_name", "Turbidity"},
            entt::attribute{"min", 1.9f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"tooltip", "Adjusts the clarity of the atmosphere. Lower values (1.9) result in a clear, blue sky, while higher values (up to 10) create a hazy, diffused appearance with more scattering of light.."},
            entt::attribute{"predicate", dynamic_sky_predicate_entt}, 
        })
        .data<&skylight_component::set_cloud_mode, &skylight_component::get_cloud_mode>("cloud_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_mode"},
            entt::attribute{"pretty_name", "Cloud Mode"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"tooltip", "Cloud rendering mode. None disables clouds, Flat uses cheap projected clouds, Volumetric uses full raymarched clouds."},
            entt::attribute{"predicate", dynamic_sky_predicate_entt},
        })
        .data<&skylight_component::set_cloud_coverage, &skylight_component::get_cloud_coverage>("cloud_coverage"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_coverage"},
            entt::attribute{"pretty_name", "Cloud Coverage"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"tooltip", "Controls cloud density. 0.0 = clear sky, 1.0 = overcast. Higher values create more clouds by lowering the density threshold."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_macro_variation, &skylight_component::get_cloud_macro_variation>("cloud_macro_variation"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_macro_variation"},
            entt::attribute{"pretty_name", "Macro Variation"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.5f},
            entt::attribute{"step", 0.02f},
            entt::attribute{"tooltip", "Weather-scale coverage variation. 0 = uniform sheet, 1 = strong clear and dense patches across the sky."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_world_space_altitude, &skylight_component::get_cloud_world_space_altitude>("cloud_world_space_altitude"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_world_space_altitude"},
            entt::attribute{"pretty_name", "World Space Altitude"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"tooltip", "On: the layer altitudes are measured from world y = 0, so the camera can fly into and above the clouds. Off: they are measured from the camera, the layer always floats above it."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_base_altitude, &skylight_component::get_cloud_base_altitude>("cloud_base_altitude"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_base_altitude"},
            entt::attribute{"pretty_name", "Base Altitude"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 100.0f},
            entt::attribute{"max", 60000.0f},
            entt::attribute{"step", 500.0f},
            entt::attribute{"tooltip", "Cloud layer base altitude in world units, above world y = 0 (or above the camera when World Space Altitude is off). Volumetric: shell bottom. Flat: projection height."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_thickness, &skylight_component::get_cloud_thickness>("cloud_thickness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_thickness"},
            entt::attribute{"pretty_name", "Thickness"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 100.0f},
            entt::attribute{"max", 40000.0f},
            entt::attribute{"step", 250.0f},
            entt::attribute{"tooltip", "Cloud layer thickness (base to top) in world units. Volumetric: slab height. Flat: optical path length."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_size, &skylight_component::get_cloud_size>("cloud_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_size"},
            entt::attribute{"pretty_name", "Cloud Size"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 1000.0f},
            entt::attribute{"max", 100000.0f},
            entt::attribute{"step", 500.0f},
            entt::attribute{"tooltip", "Typical size of a cloud mass in world units."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_density, &skylight_component::get_cloud_density>("cloud_density"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_density"},
            entt::attribute{"pretty_name", "Density"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 20.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "Extinction scale along the view ray. Higher = more opaque clouds."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_shadow_strength, &skylight_component::get_cloud_shadow_strength>("cloud_shadow_strength"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_shadow_strength"},
            entt::attribute{"pretty_name", "Shadow Strength"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 0.02f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Fraction of the view extinction applied along the sun path. Lower lets light reach deeper (brighter, softer self-shadowing)."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_brightness, &skylight_component::get_cloud_brightness>("cloud_brightness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_brightness"},
            entt::attribute{"pretty_name", "Brightness"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 0.1f},
            entt::attribute{"max", 4.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "Multiplier on the scattered cloud light (sun and ambient). 1 keeps clouds on the sky's light scale. Higher pushes them toward white."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_shadows, &skylight_component::get_cloud_shadows>("cloud_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_shadows"},
            entt::attribute{"pretty_name", "Cloud Shadows"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"tooltip", "Project the cloud layer as a soft shadow on the scene (directional light) and "
                                       "dim the sky's ambient light by its coverage. Off, the shadow costs nothing."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_shadow_opacity, &skylight_component::get_cloud_shadow_opacity>("cloud_shadow_opacity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_shadow_opacity"},
            entt::attribute{"pretty_name", "Cloud Shadow Opacity"},
            entt::attribute{"group", "Clouds"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Darkness of the projected cloud shadow. 1 = the physical sun transmittance through the layer."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_softness, &skylight_component::get_cloud_softness>("cloud_softness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_softness"},
            entt::attribute{"pretty_name", "Softness"},
            entt::attribute{"group", "Cloud Shape"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"max", 0.8f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Width of the density ramp at the cloud edge. Lower = crisper silhouettes, higher = wispy."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_detail_erode, &skylight_component::get_cloud_detail_erode>("cloud_detail_erode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_detail_erode"},
            entt::attribute{"pretty_name", "Detail Erosion"},
            entt::attribute{"group", "Cloud Shape"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 2.0f},
            entt::attribute{"step", 0.02f},
            entt::attribute{"tooltip", "Small-scale Worley erosion of the edges. Higher adds holes and wisps, more so toward the cloud tops."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_speed, &skylight_component::get_cloud_speed>("cloud_speed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_speed"},
            entt::attribute{"pretty_name", "Wind Speed (km/h)"},
            entt::attribute{"group", "Cloud Wind"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 200.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "Wind speed in km/h (1 km/h ~ 5 world units/s at the default base altitude). ~15 = fair-weather drift, ~60+ = storm."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_cloud_wind_direction, &skylight_component::get_cloud_wind_direction>("cloud_wind_direction"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cloud_wind_direction"},
            entt::attribute{"pretty_name", "Wind Direction"},
            entt::attribute{"group", "Cloud Wind"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 360.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "Direction the clouds drift toward, in degrees (0 = +X, 90 = +Z), in a scene without a Wind. In a scene with one, they drift the way it blows."},
            entt::attribute{"predicate", clouds_enabled_predicate_entt},
        })
        .data<&skylight_component::set_irradiance_intensity, &skylight_component::get_irradiance_intensity>("irradiance_intensity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "irradiance_intensity"},
            entt::attribute{"pretty_name", "Irradiance Intensity"},
            entt::attribute{"group", "Irradiance"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Strength of indirect diffuse lighting from the sky."},
        })
        .data<&skylight_component::set_irradiance_tint, &skylight_component::get_irradiance_tint>("irradiance_tint"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "irradiance_tint"},
            entt::attribute{"pretty_name", "Irradiance Tint"},
            entt::attribute{"group", "Irradiance"},
            entt::attribute{"tooltip", "Optional tint override for irradiance (white = use sky-derived color)."},
        })
        .data<&skylight_component::set_irradiance_quality, &skylight_component::get_irradiance_quality>("irradiance_quality"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "irradiance_quality"},
            entt::attribute{"pretty_name", "Irradiance Quality"},
            entt::attribute{"group", "Irradiance"},
            entt::attribute{"tooltip", "Directional variation of the ambient: Flat (L0 only) or Directional (full spherical harmonics)."},
        })
        .data<&skylight_component::set_irradiance_use_sky, &skylight_component::get_irradiance_use_sky>("irradiance_use_sky"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "irradiance_use_sky"},
            entt::attribute{"pretty_name", "Irradiance Sky Contribution"},
            entt::attribute{"group", "Irradiance"},
            entt::attribute{"tooltip", "When on, the ambient is tinted by the sky/environment color. When off, only the irradiance tint is used as a flat artist-defined ambient (sky ignored)."},
        })
        .data<&skylight_component::set_cubemap, &skylight_component::get_cubemap>("cubemap"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cubemap"},
            entt::attribute{"pretty_name", "Cubemap"},
            entt::attribute{"predicate", skybox_predicate_entt}, 
        });
}

SAVE(skylight_component)
{
    try_save(ar, ser20::make_nvp("mode", obj.get_mode()));
    try_save(ar, ser20::make_nvp("atmosphere_sun", obj.get_atmosphere_sun()));
    try_save(ar, ser20::make_nvp("sky_brightness", obj.get_sky_brightness()));
    try_save(ar, ser20::make_nvp("turbidity", obj.get_turbidity()));
    try_save(ar, ser20::make_nvp("cloud_mode", obj.get_cloud_mode()));
    try_save(ar, ser20::make_nvp("cloud_coverage", obj.get_cloud_coverage()));
    try_save(ar, ser20::make_nvp("cloud_macro_variation", obj.get_cloud_macro_variation()));
    try_save(ar, ser20::make_nvp("cloud_base_altitude", obj.get_cloud_base_altitude()));
    try_save(ar, ser20::make_nvp("cloud_thickness", obj.get_cloud_thickness()));
    try_save(ar, ser20::make_nvp("cloud_size", obj.get_cloud_size()));
    try_save(ar, ser20::make_nvp("cloud_density", obj.get_cloud_density()));
    try_save(ar, ser20::make_nvp("cloud_shadow_strength", obj.get_cloud_shadow_strength()));
    try_save(ar, ser20::make_nvp("cloud_brightness", obj.get_cloud_brightness()));
    try_save(ar, ser20::make_nvp("cloud_world_space_altitude", obj.get_cloud_world_space_altitude()));
    try_save(ar, ser20::make_nvp("cloud_shadows", obj.get_cloud_shadows()));
    try_save(ar, ser20::make_nvp("cloud_shadow_opacity", obj.get_cloud_shadow_opacity()));
    try_save(ar, ser20::make_nvp("cloud_softness", obj.get_cloud_softness()));
    try_save(ar, ser20::make_nvp("cloud_detail_erode", obj.get_cloud_detail_erode()));
    try_save(ar, ser20::make_nvp("cloud_speed", obj.get_cloud_speed()));
    try_save(ar, ser20::make_nvp("cloud_wind_direction", obj.get_cloud_wind_direction()));
    try_save(ar, ser20::make_nvp("irradiance_intensity", obj.get_irradiance_intensity()));
    try_save(ar, ser20::make_nvp("irradiance_tint", obj.get_irradiance_tint()));
    try_save(ar, ser20::make_nvp("irradiance_quality", obj.get_irradiance_quality()));
    try_save(ar, ser20::make_nvp("irradiance_use_sky", obj.get_irradiance_use_sky()));
    try_save(ar, ser20::make_nvp("cubemap", obj.get_cubemap()));
}
SAVE_INSTANTIATE(skylight_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(skylight_component, ser20::oarchive_binary_t);

LOAD(skylight_component)
{
    skylight_component::sky_mode mode{skylight_component::sky_mode::perez};
    if(try_load(ar, ser20::make_nvp("mode", mode)))
    {
        obj.set_mode(mode);
    }

    bool atmosphere_sun{true};
    if(try_load(ar, ser20::make_nvp("atmosphere_sun", atmosphere_sun)))
    {
        obj.set_atmosphere_sun(atmosphere_sun);
    }

    float sky_brightness{1.0f};
    if(try_load(ar, ser20::make_nvp("sky_brightness", sky_brightness)))
    {
        obj.set_sky_brightness(sky_brightness);
    }

    float turbidity{};
    if(try_load(ar, ser20::make_nvp("turbidity", turbidity)))
    {
        obj.set_turbidity(turbidity);
    }

    skylight_component::cloud_mode cloud_mode{skylight_component::cloud_mode::volumetric};
    if(try_load(ar, ser20::make_nvp("cloud_mode", cloud_mode)))
    {
        obj.set_cloud_mode(cloud_mode);
    }

    float cloud_coverage{};
    if(try_load(ar, ser20::make_nvp("cloud_coverage", cloud_coverage)))
    {
        obj.set_cloud_coverage(cloud_coverage);
    }

    float cloud_macro_variation{};
    if(try_load(ar, ser20::make_nvp("cloud_macro_variation", cloud_macro_variation)))
    {
        obj.set_cloud_macro_variation(cloud_macro_variation);
    }
    else if(try_load(ar, ser20::make_nvp("cloud_vol_macro_strength", cloud_macro_variation)))
    {
        obj.set_cloud_macro_variation(cloud_macro_variation);
    }

    float cloud_base_altitude{};
    if(try_load(ar, ser20::make_nvp("cloud_base_altitude", cloud_base_altitude)))
    {
        obj.set_cloud_base_altitude(cloud_base_altitude);
    }

    float cloud_thickness{};
    if(try_load(ar, ser20::make_nvp("cloud_thickness", cloud_thickness)))
    {
        obj.set_cloud_thickness(cloud_thickness);
    }
    else
    {
        // Pre-collapse scenes stored the top altitude.
        float cloud_top_altitude{};
        if(try_load(ar, ser20::make_nvp("cloud_top_altitude", cloud_top_altitude)))
        {
            obj.set_cloud_thickness(cloud_top_altitude - obj.get_cloud_base_altitude());
        }
    }

    float cloud_size{};
    if(try_load(ar, ser20::make_nvp("cloud_size", cloud_size)))
    {
        obj.set_cloud_size(cloud_size);
    }
    else
    {
        // Pre-collapse scenes stored the world-to-noise scale.
        float cloud_vol_uv_scale{};
        if(try_load(ar, ser20::make_nvp("cloud_vol_uv_scale", cloud_vol_uv_scale)) && cloud_vol_uv_scale > 0.0f)
        {
            obj.set_cloud_size(1.0f / cloud_vol_uv_scale);
        }
    }

    // Pre-collapse scenes split the extinction into density * absorption (view) and
    // density * light_absorption (sun path); fold both into density / shadow_strength.
    constexpr float legacy_absorption_default = 0.08f;
    constexpr float legacy_shadow_extinction_scale = 0.2f;
    float cloud_density{};
    const bool has_density = try_load(ar, ser20::make_nvp("cloud_density", cloud_density));
    float cloud_absorption{legacy_absorption_default};
    const bool has_absorption = try_load(ar, ser20::make_nvp("cloud_absorption", cloud_absorption));
    if(has_density)
    {
        obj.set_cloud_density(has_absorption ? cloud_density * cloud_absorption / legacy_absorption_default : cloud_density);
    }

    float cloud_shadow_strength{};
    if(try_load(ar, ser20::make_nvp("cloud_shadow_strength", cloud_shadow_strength)))
    {
        obj.set_cloud_shadow_strength(cloud_shadow_strength);
    }
    else
    {
        float cloud_light_absorption{};
        if(try_load(ar, ser20::make_nvp("cloud_light_absorption", cloud_light_absorption)))
        {
            obj.set_cloud_shadow_strength(legacy_shadow_extinction_scale * cloud_light_absorption /
                                          math::max(cloud_absorption, 0.01f));
        }
    }

    float cloud_brightness{};
    if(try_load(ar, ser20::make_nvp("cloud_brightness", cloud_brightness)))
    {
        obj.set_cloud_brightness(cloud_brightness);
    }

    bool cloud_world_space_altitude{true};
    if(try_load(ar, ser20::make_nvp("cloud_world_space_altitude", cloud_world_space_altitude)))
    {
        obj.set_cloud_world_space_altitude(cloud_world_space_altitude);
    }

    bool cloud_shadows{false};
    if(try_load(ar, ser20::make_nvp("cloud_shadows", cloud_shadows)))
    {
        obj.set_cloud_shadows(cloud_shadows);
    }

    float cloud_shadow_opacity{};
    if(try_load(ar, ser20::make_nvp("cloud_shadow_opacity", cloud_shadow_opacity)))
    {
        obj.set_cloud_shadow_opacity(cloud_shadow_opacity);
    }

    float cloud_softness{};
    if(try_load(ar, ser20::make_nvp("cloud_softness", cloud_softness)))
    {
        obj.set_cloud_softness(cloud_softness);
    }
    else if(try_load(ar, ser20::make_nvp("cloud_vol_edge_width", cloud_softness)))
    {
        obj.set_cloud_softness(cloud_softness);
    }

    float cloud_detail_erode{};
    if(try_load(ar, ser20::make_nvp("cloud_detail_erode", cloud_detail_erode)))
    {
        obj.set_cloud_detail_erode(cloud_detail_erode);
    }
    else if(try_load(ar, ser20::make_nvp("cloud_vol_detail_erode", cloud_detail_erode)))
    {
        obj.set_cloud_detail_erode(cloud_detail_erode);
    }

    float cloud_speed{};
    if(try_load(ar, ser20::make_nvp("cloud_speed", cloud_speed)))
    {
        obj.set_cloud_speed(cloud_speed);
    }

    float cloud_wind_direction{};
    if(try_load(ar, ser20::make_nvp("cloud_wind_direction", cloud_wind_direction)))
    {
        obj.set_cloud_wind_direction(cloud_wind_direction);
    }

    float irradiance_intensity{};
    if(try_load(ar, ser20::make_nvp("irradiance_intensity", irradiance_intensity)))
    {
        obj.set_irradiance_intensity(irradiance_intensity);
    }

    // Read over the live tint: a load that lists one of its channels keeps the others.
    math::color irradiance_tint = obj.get_irradiance_tint();
    if(try_load(ar, ser20::make_nvp("irradiance_tint", irradiance_tint)))
    {
        obj.set_irradiance_tint(irradiance_tint);
    }

    skylight_component::irradiance_quality irradiance_quality{skylight_component::irradiance_quality::flat};
    if(try_load(ar, ser20::make_nvp("irradiance_quality", irradiance_quality)))
    {
        obj.set_irradiance_quality(irradiance_quality);
    }

    bool irradiance_use_sky{true};
    if(try_load(ar, ser20::make_nvp("irradiance_use_sky", irradiance_use_sky)))
    {
        obj.set_irradiance_use_sky(irradiance_use_sky);
    }

    asset_handle<gfx::texture> cubemap;
    if(try_load(ar, ser20::make_nvp("cubemap", cubemap)))
    {
        obj.set_cubemap(cubemap);
    }
}
LOAD_INSTANTIATE(skylight_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(skylight_component, ser20::iarchive_binary_t);
} // namespace unravel
