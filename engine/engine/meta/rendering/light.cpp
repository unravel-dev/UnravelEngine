#include "light.hpp"
#include <engine/meta/core/math/vector.hpp>
#include <engine/rendering/cascade_placement.h>

#include <algorithm>
#include <iterator>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{
REFLECT(light)
{
    
    
    auto directional_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light>();
            if(!data)
            {
                return false;
            }
            return data->type == light_type::directional;
        });   
    auto point_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light>();
            if(!data)
            {
                return false;
            }
            return data->type == light_type::point;
        });
    auto spot_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light>();
            if(!data)
            {
                return false;
            }
            return data->type == light_type::spot;
        });
    auto local_light_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light>();
            if(!data)
            {
                return false;
            }
            return data->type == light_type::point || data->type == light_type::spot;
        });

    auto has_draw_distance_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light>();
            return data != nullptr && data->type != light_type::directional && data->max_draw_distance > 0.0f;
        });

    auto casts_shadows_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light>();
            if(!data)
            {
                return false;
            }
            return data->casts_shadows;
        });
    auto casts_shadows_and_is_directional_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light>();
            if(!data)
            {
                return false;
            }
            return data->casts_shadows && data->type == light_type::directional;
        });

        auto casts_shadows_and_is_point_predicate_entt = entt::property_predicate<bool>(
            [](const entt::meta_any& obj)
            {
                auto data = obj.try_cast<light>();
                if(!data)
                {
                    return false;
                }
                return data->casts_shadows && data->type == light_type::point;
            });

    entt::meta_factory<light::spot>{}
        .type("light::spot"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "light::spot"},
            entt::attribute{"pretty_name", "Spot"},
        })
        .data<&light::spot::set_range, &light::spot::get_range>("range"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "range"},
            entt::attribute{"pretty_name", "Range"},
            entt::attribute{"min", 0.1f},
            entt::attribute{"tooltip", "How far the light reaches, in metres."},
        })
        .data<&light::spot::set_inner_angle, &light::spot::get_inner_angle>("inner_angle"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "inner_angle"},
            entt::attribute{"pretty_name", "Inner Angle"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"max", 85.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "Full angle, in degrees, of the cone lit at full strength."},
        })
        .data<&light::spot::set_outer_angle, &light::spot::get_outer_angle>("outer_angle"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "outer_angle"},
            entt::attribute{"pretty_name", "Outer Angle"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"max", 90.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip",
                            "Full angle, in degrees, of the whole cone. The light fades out from the Inner Angle to "
                            "this one."},
        });

    entt::meta_factory<light::point_shadowmap_params>{}
        .type("light::point_shadowmap_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "light::point_shadowmap_params"},
            entt::attribute{"pretty_name", "Point Shadowmap Params"},
        })
        .data<&light::point_shadowmap_params::fov_x_adjust>("fov_x_adjust"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fov_x_adjust"},
            entt::attribute{"pretty_name", "Face Width"},
            entt::attribute{"min", -20.0f},
            entt::attribute{"max", 20.0f},
            entt::attribute{"step", 0.0001f},
            entt::attribute{"tooltip",
                            "Degrees added to the width of the four faces a point light's shadow map is drawn in. "
                            "Raise it when a line without shadow shows between two faces."},
        })
        .data<&light::point_shadowmap_params::fov_y_adjust>("fov_y_adjust"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fov_y_adjust"},
            entt::attribute{"pretty_name", "Face Height"},
            entt::attribute{"min", -20.0f},
            entt::attribute{"max", 20.0f},
            entt::attribute{"step", 0.0001f},
            entt::attribute{"tooltip",
                            "Degrees added to the height of the four faces a point light's shadow map is drawn in. "
                            "Raise it when a line without shadow shows between two faces."},
        })
        .data<&light::point_shadowmap_params::stencil_pack>("stencil_pack"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "stencil_pack"},
            entt::attribute{"pretty_name", "Tight Packing"},
            entt::attribute{"tooltip",
                            "Packs the four faces so that they fill the shadow map, which gives sharper shadows at "
                            "the same Resolution."},
        });

    entt::meta_factory<light::point>{}
        .type("point"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "point"},
            entt::attribute{"pretty_name", "Point"},
        })
        .data<&light::point::range>("range"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "range"},
            entt::attribute{"pretty_name", "Range"},
            entt::attribute{"min", 0.1f},
            entt::attribute{"tooltip", "How far the light reaches, in metres."},
        });

    // Split i shows while there is a cascade after the one it ends.
    const auto make_split_predicate = [](std::uint32_t index)
    {
        return entt::property_predicate<bool>(
            [index](const entt::meta_any& obj)
            {
                auto data = obj.try_cast<light::directional_shadowmap_params>();
                return data != nullptr && std::uint32_t(data->num_splits) > index + 1;
            });
    };

    entt::meta_factory<light::directional_shadowmap_params>{}
        .type("light::directional_shadowmap_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "light::directional_shadowmap_params"},
            entt::attribute{"pretty_name", "Directional Shadowmap Params"},
        })
        .data<&light::directional_shadowmap_params::num_splits>("splits"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "splits"},
            entt::attribute{"pretty_name", "Cascade Count"},
            entt::attribute{"min", 1},
            entt::attribute{"max", 4},
            entt::attribute{"tooltip",
                            "Number of cascades the view is split into. More cascades keep shadows sharp farther "
                            "from the camera and draw the casters more times."},
        })
        .data<&light::directional_shadowmap_params::split_1>("split_1"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "split_1"},
            entt::attribute{"pretty_name", "Split 1"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip",
                            "View distance in metres where the first cascade ends and the second begins. A nearer "
                            "split gives sharper shadows close to the camera."},
            entt::attribute{"predicate", make_split_predicate(0)},
            entt::attribute{"replaces", std::vector<std::string>{"distribution"}},
        })
        .data<&light::directional_shadowmap_params::split_2>("split_2"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "split_2"},
            entt::attribute{"pretty_name", "Split 2"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "View distance in metres where the second cascade ends and the third begins."},
            entt::attribute{"predicate", make_split_predicate(1)},
            entt::attribute{"replaces", std::vector<std::string>{"distribution"}},
        })
        .data<&light::directional_shadowmap_params::split_3>("split_3"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "split_3"},
            entt::attribute{"pretty_name", "Split 3"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "View distance in metres where the third cascade ends and the last begins."},
            entt::attribute{"predicate", make_split_predicate(2)},
            entt::attribute{"replaces", std::vector<std::string>{"distribution"}},
        })
        .data<&light::directional_shadowmap_params::last_border>("last_border"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "last_border"},
            entt::attribute{"pretty_name", "Fade Distance"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "Distance in metres before the Shadow Distance over which the last cascade fades out."},
        })
        .data<&light::directional_shadowmap_params::stabilize>("stabilize"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "stabilize"},
            entt::attribute{"pretty_name", "Stabilize"},
            entt::attribute{"tooltip",
                            "Keeps the edges of the shadows still while the camera moves or turns. Off, each "
                            "cascade fits the view more tightly and its edges shimmer."},
        });

    entt::meta_factory<light::directional>{}
        .type("light::directional"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "directional"},
            entt::attribute{"pretty_name", "Directional"},
        });

    entt::meta_factory<light_type>{}
        .type("light_type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "light_type"},
            entt::attribute{"pretty_name", "Light Type"},
        })
        .data<light_type::spot>("spot"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "spot"},
            entt::attribute{"pretty_name", "Spot"} 
        })
        .data<light_type::point>("point"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "point"},
            entt::attribute{"pretty_name", "Point"} 
        })
        .data<light_type::directional>("directional"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "directional"},
            entt::attribute{"pretty_name", "Directional"} 
        });

    entt::meta_factory<sm_depth>{}
        .type("sm_depth"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sm_depth"},
            entt::attribute{"pretty_name", "Shadowmap Depth"},
        })
        .data<sm_depth::invz>("invz"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "invz"},
            entt::attribute{"pretty_name", "Inverse"} 
        })
        .data<sm_depth::linear>("linear"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "linear"},
            entt::attribute{"pretty_name", "Linear"} 
        });

    entt::meta_factory<sm_impl>{}
        .type("sm_impl"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sm_impl"},
            entt::attribute{"pretty_name", "Shadowmap Implementation"},
        })
        .data<sm_impl::hard>("hard"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "hard"},
            entt::attribute{"pretty_name", "Hard"} 
        })
        .data<sm_impl::pcf>("pcf"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "pcf"},
            entt::attribute{"pretty_name", "Soft (PCF)"} 
        })
        .data<sm_impl::pcss>("pcss"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "pcss"},
            entt::attribute{"pretty_name", "Contact Hardening (PCSS)"} 
        })
        .data<sm_impl::vsm>("vsm"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "vsm"},
            entt::attribute{"pretty_name", "Variance (VSM)"} 
        })
        .data<sm_impl::esm>("esm"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "esm"},
            entt::attribute{"pretty_name", "Exponential (ESM)"} 
        });

    // Predicates for sm_impl types
    auto sm_impl_pcf_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light::shadowmap_params>();
            if(!data)
            {
                return false;
            }
            return data->type == sm_impl::pcf;
        });
    auto sm_impl_pcss_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light::shadowmap_params>();
            if(!data)
            {
                return false;
            }
            return data->type == sm_impl::pcss;
        });
    auto sm_impl_vsm_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light::shadowmap_params>();
            if(!data)
            {
                return false;
            }
            return data->type == sm_impl::vsm;
        });
    auto sm_impl_esm_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light::shadowmap_params>();
            if(!data)
            {
                return false;
            }
            return data->type == sm_impl::esm;
        });

    // The two softness values pick one filter together.
    const char* softness_tooltip = "The larger of Softness X and Softness Y picks the filter: below 0.75 it covers 3 x 3 "
                                   "texels of the shadow map, below 1.25 5 x 5 and from 1.25 7 x 7. Point lights use a "
                                   "quarter of that softness.";

    // Reflection for pcf_impl_params
    entt::meta_factory<light::shadowmap_params::pcf_impl_params>{}
        .type("light::shadowmap_params::pcf_impl_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pcf_impl_params"},
            entt::attribute{"pretty_name", "PCF Implementation Params"},
        })
        .data<&light::shadowmap_params::pcf_impl_params::x_offset>("x_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "x_offset"},
            entt::attribute{"pretty_name", "Softness X"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 3.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", softness_tooltip},
        })
        .data<&light::shadowmap_params::pcf_impl_params::y_offset>("y_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "y_offset"},
            entt::attribute{"pretty_name", "Softness Y"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 3.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", softness_tooltip},
        });

    // Reflection for pcss_impl_params
    entt::meta_factory<light::shadowmap_params::pcss_impl_params>{}
        .type("light::shadowmap_params::pcss_impl_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pcss_impl_params"},
            entt::attribute{"pretty_name", "PCSS Implementation Params"},
        })
        .data<&light::shadowmap_params::pcss_impl_params::penumbra_x_offset>("penumbra_x_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "penumbra_x_offset"},
            entt::attribute{"pretty_name", "Penumbra Width"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "How fast shadows blur across the shadow map with the distance from their caster. 0 "
                            "keeps them sharp."},
        })
        .data<&light::shadowmap_params::pcss_impl_params::penumbra_y_offset>("penumbra_y_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "penumbra_y_offset"},
            entt::attribute{"pretty_name", "Penumbra Height"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "How fast shadows blur along the shadow map with the distance from their caster. 0 "
                            "keeps them sharp."},
        });

    // Reflection for vsm_impl_params
    entt::meta_factory<light::shadowmap_params::vsm_impl_params>{}
        .type("light::shadowmap_params::vsm_impl_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "vsm_impl_params"},
            entt::attribute{"pretty_name", "VSM Implementation Params"},
        })
        .data<&light::shadowmap_params::vsm_impl_params::min_variance>("min_variance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "min_variance"},
            entt::attribute{"pretty_name", "Min Variance"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 0.1f},
            entt::attribute{"step", 0.00001f},
            entt::attribute{"tooltip",
                            "Smallest depth variance the filter assumes. Raise it against speckles on lit surfaces, "
                            "lower it when shadows look washed out."},
        })
        .data<&light::shadowmap_params::vsm_impl_params::depth_multiplier>("depth_multiplier"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "depth_multiplier"},
            entt::attribute{"pretty_name", "Contrast"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"max", 1000.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip",
                            "Scale of the depths the filter compares. Higher values give darker shadows with harder "
                            "edges."},
        })
        .data<&light::shadowmap_params::vsm_impl_params::do_blur>("do_blur"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "do_blur"},
            entt::attribute{"pretty_name", "Blur Shadow Map"},
            entt::attribute{"tooltip", "Blurs the shadow map, which softens the edges of the shadows."},
        })
        .data<&light::shadowmap_params::vsm_impl_params::blur_x_offset>("blur_x_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "blur_x_offset"},
            entt::attribute{"pretty_name", "Blur Width"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 3.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Width of the blur, in texels of the shadow map between two samples."},
        })
        .data<&light::shadowmap_params::vsm_impl_params::blur_y_offset>("blur_y_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "blur_y_offset"},
            entt::attribute{"pretty_name", "Blur Height"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 3.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Height of the blur, in texels of the shadow map between two samples."},
        });

    // Reflection for esm_impl_params
    entt::meta_factory<light::shadowmap_params::esm_impl_params>{}
        .type("light::shadowmap_params::esm_impl_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "esm_impl_params"},
            entt::attribute{"pretty_name", "ESM Implementation Params"},
        })
        .data<&light::shadowmap_params::esm_impl_params::hardness>("hardness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "hardness"},
            entt::attribute{"pretty_name", "Hardness"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "Share of the Contrast that is used, from 0 to 1. Low values give softer shadows and "
                            "let light through thin casters."},
        })
        .data<&light::shadowmap_params::esm_impl_params::depth_multiplier>("depth_multiplier"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "depth_multiplier"},
            entt::attribute{"pretty_name", "Contrast"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"max", 15000.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip",
                            "How fast light falls off behind a caster. Higher values give darker shadows where they "
                            "touch their caster."},
        })
        .data<&light::shadowmap_params::esm_impl_params::do_blur>("do_blur"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "do_blur"},
            entt::attribute{"pretty_name", "Blur Shadow Map"},
            entt::attribute{"tooltip", "Blurs the shadow map, which softens the edges of the shadows."},
        })
        .data<&light::shadowmap_params::esm_impl_params::blur_x_offset>("blur_x_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "blur_x_offset"},
            entt::attribute{"pretty_name", "Blur Width"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 3.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Width of the blur, in texels of the shadow map between two samples."},
        })
        .data<&light::shadowmap_params::esm_impl_params::blur_y_offset>("blur_y_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "blur_y_offset"},
            entt::attribute{"pretty_name", "Blur Height"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 3.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Height of the blur, in texels of the shadow map between two samples."},
        });

    entt::meta_factory<sm_resolution>{}
        .type("sm_resolution"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sm_resolution"},
            entt::attribute{"pretty_name", "Shadowmap Resolution"},
        })
        .data<sm_resolution::low>("low"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "low"},
            entt::attribute{"pretty_name", "Low"} 
        })
        .data<sm_resolution::medium>("medium"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "medium"},
            entt::attribute{"pretty_name", "Medium"} 
        })
        .data<sm_resolution::high>("high"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "high"},
            entt::attribute{"pretty_name", "High"} 
        })
        .data<sm_resolution::very_high>("very_high"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "very_high"},
            entt::attribute{"pretty_name", "Very High"} 
        });

    entt::meta_factory<light::shadowmap_params>{}
        .type("light::shadowmap_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "shadowmap_params"},
            entt::attribute{"pretty_name", "Shadowmap Params"},
        })
        .data<&light::shadowmap_params::type>("type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "type"},
            entt::attribute{"pretty_name", "Filter"},
            entt::attribute{"tooltip",
                            "How the edges of the shadows are filtered. Hard is the cheapest. Soft blurs every edge "
                            "alike. Contact Hardening blurs more the farther the shadow is from its caster. "
                            "Variance and Exponential blur the shadow map itself and can leak light."},
        })
        .data<&light::shadowmap_params::strength>("strength"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "strength"},
            entt::attribute{"pretty_name", "Strength"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "How dark the shadows are. At 0.7 a shadowed place still gets 30 % of the light. At 0 the "
                            "light casts no shadows and does not pay for them."},
        })
        .data<&light::shadowmap_params::pcf>("pcf"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pcf"},
            entt::attribute{"pretty_name", "PCF"},
            entt::attribute{"flattable", true},
            entt::attribute{"predicate", sm_impl_pcf_predicate_entt},
        })
        .data<&light::shadowmap_params::pcss>("pcss"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pcss"},
            entt::attribute{"pretty_name", "PCSS"},
            entt::attribute{"flattable", true},
            entt::attribute{"predicate", sm_impl_pcss_predicate_entt},
        })
        .data<&light::shadowmap_params::vsm>("vsm"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "vsm"},
            entt::attribute{"pretty_name", "VSM"},
            entt::attribute{"flattable", true},
            entt::attribute{"predicate", sm_impl_vsm_predicate_entt},
        })
        .data<&light::shadowmap_params::esm>("esm"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "esm"},
            entt::attribute{"pretty_name", "ESM"},
            entt::attribute{"flattable", true},
            entt::attribute{"predicate", sm_impl_esm_predicate_entt},
        })
        .data<&light::shadowmap_params::depth>("depth"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "depth"},
            entt::attribute{"pretty_name", "Depth Encoding"},
            entt::attribute{"tooltip",
                            "How the shadow map of a point or spot light stores depth. Inverse is precise near the "
                            "light, Linear is even over the whole reach. A directional light's is always even."},
            entt::attribute{"group", "Advanced"},
            entt::attribute{"group_foldable", true},
            entt::attribute{"group_collapsed", true},
        })
        .data<&light::shadowmap_params::resolution>("resolution"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "resolution"},
            entt::attribute{"pretty_name", "Resolution"},
            entt::attribute{"tooltip",
                            "Side of the shadow map in texels: 256 for Low, 512 for Medium, 1024 for High and 2048 "
                            "for Very High. A directional light has one map of that size for each cascade."},
        })
        .data<&light::shadowmap_params::bias>("depth_bias_texels"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "depth_bias_texels"},
            entt::attribute{"former_name", "bias"},
            entt::attribute{"pretty_name", "Depth Bias"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "Moves what is compared toward the light, in texels of the shadow map. Raise it against "
                            "stripes on lit surfaces, lower it when shadows come away from their casters."},
        })
        .data<&light::shadowmap_params::slope_bias>("slope_bias_texels"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "slope_bias_texels"},
            entt::attribute{"former_name", "slope_bias"},
            entt::attribute{"pretty_name", "Slope Bias"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "Depth Bias added as a surface turns away from the light, in texels of the shadow map "
                            "per unit of slope."},
        })
        .data<&light::shadowmap_params::normal_bias>("normal_bias_texels"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "normal_bias_texels"},
            entt::attribute{"former_name", "normal_bias"},
            entt::attribute{"pretty_name", "Normal Bias"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "Moves what is compared along the surface normal, in texels of the shadow map. It has "
                            "no effect on a surface that faces the light."},
        })
        .data<&light::shadowmap_params::near_plane>("near_plane"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "near_plane"},
            entt::attribute{"pretty_name", "Near Plane"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"tooltip",
                            "Distance in metres where shadows begin: from the light for a point or spot light, from "
                            "the camera for a directional light. Casters nearer to a point or spot light cast no "
                            "shadow."},
            entt::attribute{"group", "Advanced"},
        })
        .data<&light::shadowmap_params::far_plane>("far_plane"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "far_plane"},
            entt::attribute{"pretty_name", "Shadow Distance"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"max", 10000.0f},
            entt::attribute{"tooltip",
                            "Distance from the camera, in metres, up to which a directional light casts shadows. A "
                            "shorter distance gives sharper shadows. Point and spot lights cast shadows over their "
                            "Range."},
        })
        .data<&light::shadowmap_params::show_coverage>("show_coverage"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "show_coverage"},
            entt::attribute{"pretty_name", "Show Coverage"},
            entt::attribute{"tooltip",
                            "Tints what the shadow map covers. A directional light's cascades show in green, "
                            "yellow, blue and red."},
        });


    auto contact_shadow_enabled_predicate_entt = entt::property_predicate<bool>(
        [](const entt::meta_any& obj)
        {
            auto data = obj.try_cast<light::contact_shadow_params>();
            if(!data)
            {
                return false;
            }
            return data->enabled;
        });

    entt::meta_factory<light::contact_shadow_params>{}
        .type("light::contact_shadow_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "contact_shadow_params"},
            entt::attribute{"pretty_name", "Contact Shadow Params"},
        })
        .data<&light::contact_shadow_params::enabled>("enabled"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "enabled"},
            entt::attribute{"pretty_name", "Enabled"},
            entt::attribute{"tooltip", "Enable screen-space contact shadows for fine detail at object contact points."},
        })
        .data<&light::contact_shadow_params::ray_length>("ray_length"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ray_length"},
            entt::attribute{"pretty_name", "Ray Length"},
            entt::attribute{"min", 0.01f},
            entt::attribute{"max", 2.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Ray length in world units along the light. Longer rays catch occluders farther from the contact. Near the camera the ray is shortened to a bounded number of pixels."},
            entt::attribute{"predicate", contact_shadow_enabled_predicate_entt},
        })
        .data<&light::contact_shadow_params::occluder_thickness>("occluder_thickness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "occluder_thickness"},
            entt::attribute{"former_name", "thickness"},
            entt::attribute{"pretty_name", "Occluder Thickness"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.005f},
            entt::attribute{"tooltip", "Minimum occluder thickness in world units. Larger values let thin objects cast longer contact shadows but darken the ground beside objects."},
            entt::attribute{"predicate", contact_shadow_enabled_predicate_entt},
        })
        .data<&light::contact_shadow_params::max_distance>("max_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_distance"},
            entt::attribute{"pretty_name", "Max Distance"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1000.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "Distance from the camera in world units where contact shadows fade out. 0 = unlimited."},
            entt::attribute{"predicate", contact_shadow_enabled_predicate_entt},
        })
        .data<&light::contact_shadow_params::opacity>("opacity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "opacity"},
            entt::attribute{"pretty_name", "Opacity"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip", "Strength of the contact shadow."},
            entt::attribute{"predicate", contact_shadow_enabled_predicate_entt},
        });

    entt::meta_factory<light>{}
        .type("light"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "light"},
            entt::attribute{"pretty_name", "Light"},
        })
        .data<&light::color>("color"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "color"},
            entt::attribute{"pretty_name", "Color"} 
        })
        .data<&light::use_temperature>("use_temperature"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "use_temperature"},
            entt::attribute{"pretty_name", "Use Temperature"},
            entt::attribute{"tooltip", "Gives the light the color of its Temperature. The Color then tints it."},
        })
        .data<&light::temperature>("temperature"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "temperature"},
            entt::attribute{"pretty_name", "Temperature"},
            entt::attribute{"min", light::min_temperature},
            entt::attribute{"max", light::max_temperature},
            entt::attribute{"type", "color_temperature"},
            entt::attribute{"toggle_property", "use_temperature"},
            entt::attribute{"format", "%.0f K"},
            entt::attribute{"tooltip", "Color temperature in Kelvin, as light bulbs are sold by. A candle is about "
                                       "1900, a warm light bulb 2700, daylight 6500 and a clear blue sky above 10000. "
                                       "The Color tints it, and the brightness stays the same."},
        })
        .data<&light::intensity>("intensity"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "intensity"},
            entt::attribute{"pretty_name", "Intensity"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip",
                            "Directional: illuminance on a surface facing the light. Point / spot: luminous "
                            "intensity - the illuminance at distance d is intensity / d^2."},
        })
        .data<&light::indirect_intensity>("indirect_intensity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "indirect_intensity"},
            entt::attribute{"pretty_name", "Indirect Intensity"},
            entt::attribute{"tooltip", "Scale of the light in the global illumination: what it bounces. 0 leaves it out."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.05f},
        })
        .data<&light::volumetric_intensity>("volumetric_intensity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "volumetric_intensity"},
            entt::attribute{"pretty_name", "Volumetric Intensity"},
            entt::attribute{"tooltip", "Scale of the light in the fog: its glow and light shafts. 0 leaves it out. "
                                       "Point and spot lights show only in volumetric fog."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.05f},
        })
        .data<&light::type>("type"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "type"},
            entt::attribute{"pretty_name", "Type"} 
        })
        .data<&light::directional_data>("directional_data"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "directional_data"},
            entt::attribute{"pretty_name", "Directional"},
            entt::attribute{"flattable", true},
            entt::attribute{"predicate", directional_predicate_entt}
        })
        .data<&light::point_data>("point_data"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "point_data"},
            entt::attribute{"pretty_name", "Point"},
            entt::attribute{"flattable", true},
            entt::attribute{"predicate", point_predicate_entt}
        })
        .data<&light::spot_data>("spot_data"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "spot_data"},
            entt::attribute{"pretty_name", "Spot"},
            entt::attribute{"flattable", true},
            entt::attribute{"predicate", spot_predicate_entt}
        })
        .data<&light::source_radius>("source_radius"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "source_radius"},
            entt::attribute{"pretty_name", "Source Radius"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "Radius of the emitting sphere. Widens and softens the highlight without changing "
                            "the light emitted. 0 = a point source."},
            entt::attribute{"predicate", local_light_predicate_entt}
        })
        .data<&light::source_length>("source_length"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "source_length"},
            entt::attribute{"pretty_name", "Source Length"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"tooltip",
                            "Length of the emitting tube along the light's local Y axis. Stretches the "
                            "highlight and spreads the light along the tube. 0 = a sphere."},
            entt::attribute{"predicate", local_light_predicate_entt}
        })
        .data<&light::max_draw_distance>("max_draw_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_draw_distance"},
            entt::attribute{"pretty_name", "Max Draw Distance (m)"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip",
                            "Distance from the camera to the light beyond which the light is off, with its shadows and "
                            "what it bounces. A light that is off costs nothing to draw. Reflection probes keep the "
                            "light at any distance. 0 = no limit."},
            entt::attribute{"predicate", local_light_predicate_entt}
        })
        .data<&light::draw_distance_fade>("draw_distance_fade"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "draw_distance_fade"},
            entt::attribute{"pretty_name", "Draw Distance Fade (m)"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.5f},
            entt::attribute{"tooltip",
                            "Distance before Max Draw Distance over which the light fades out, so it never switches "
                            "off in view."},
            entt::attribute{"predicate", has_draw_distance_predicate_entt}
        })
        .data<&light::casts_shadows>("casts_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "casts_shadows"},
            entt::attribute{"pretty_name", "Casts Shadows"},
            entt::attribute{"tooltip", "Whether objects block this light."},
        })
        .data<&light::shadow_params>("shadow_params"_hs)
        .custom<entt::attributes>(entt::attributes{ 
            entt::attribute{"name", "shadow_params"},
            entt::attribute{"pretty_name", "Shadows"},
            entt::attribute{"predicate", casts_shadows_predicate_entt},
            entt::attribute{"tooltip", "How the light casts shadows."},
        })
        .data<&light::directional_shadow_params>("directional_shadow_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "directional_shadow_params"},
            entt::attribute{"pretty_name", "Shadow Cascades"},
            entt::attribute{"predicate", casts_shadows_and_is_directional_predicate_entt},
            entt::attribute{"tooltip", "How the shadow maps split the view of a directional light."},
        })
        .data<&light::point_shadow_params>("point_shadow_params"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "point_shadow_params"},
            entt::attribute{"pretty_name", "Shadow Map Faces"},
            entt::attribute{"predicate", casts_shadows_and_is_point_predicate_entt},
            entt::attribute{"tooltip", "How a point light's shadow map covers the directions around it."},
            entt::attribute{"foldable", true},
            entt::attribute{"collapsed", true},
        })
        .data<&light::contact_shadow>("contact_shadow"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "contact_shadow"},
            entt::attribute{"pretty_name", "Contact Shadow"},
            entt::attribute{"tooltip", "Screen-space contact shadows for fine shadow detail at object contact points."},
        });
}

SAVE(light::spot_shadowmap_params)
{
}
SAVE_INSTANTIATE(light::spot_shadowmap_params, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::spot_shadowmap_params, ser20::oarchive_binary_t);

SAVE(light::spot)
{
    try_save(ar, ser20::make_nvp("range", obj.range));
    try_save(ar, ser20::make_nvp("inner_angle", obj.inner_angle));
    try_save(ar, ser20::make_nvp("outer_angle", obj.outer_angle));
}
SAVE_INSTANTIATE(light::spot, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::spot, ser20::oarchive_binary_t);

SAVE(light::point_shadowmap_params)
{
    try_save(ar, ser20::make_nvp("fov_x_adjust", obj.fov_x_adjust));
    try_save(ar, ser20::make_nvp("fov_y_adjust", obj.fov_y_adjust));
    try_save(ar, ser20::make_nvp("stencil_pack", obj.stencil_pack));
}
SAVE_INSTANTIATE(light::point_shadowmap_params, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::point_shadowmap_params, ser20::oarchive_binary_t);

SAVE(light::point)
{
    try_save(ar, ser20::make_nvp("range", obj.range));
}
SAVE_INSTANTIATE(light::point, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::point, ser20::oarchive_binary_t);

SAVE(light::directional_shadowmap_params)
{
    try_save(ar, ser20::make_nvp("splits", obj.num_splits));
    try_save(ar, ser20::make_nvp("split_1", obj.split_1));
    try_save(ar, ser20::make_nvp("split_2", obj.split_2));
    try_save(ar, ser20::make_nvp("split_3", obj.split_3));
    try_save(ar, ser20::make_nvp("last_border", obj.last_border));
    try_save(ar, ser20::make_nvp("stabilize", obj.stabilize));
}
SAVE_INSTANTIATE(light::directional_shadowmap_params, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::directional_shadowmap_params, ser20::oarchive_binary_t);

SAVE(light::directional)
{
}
SAVE_INSTANTIATE(light::directional, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::directional, ser20::oarchive_binary_t);

SERIALIZE_INLINE(light::shadowmap_params::hard_impl_params)
{
}

SERIALIZE_INLINE(light::shadowmap_params::pcf_impl_params)
{
    try_serialize(ar, ser20::make_nvp("x_offset", obj.x_offset));
    try_serialize(ar, ser20::make_nvp("y_offset", obj.y_offset));
}

SERIALIZE_INLINE(light::shadowmap_params::pcss_impl_params)
{
    try_serialize(ar, ser20::make_nvp("penumbra_x_offset", obj.penumbra_x_offset));
    try_serialize(ar, ser20::make_nvp("penumbra_y_offset", obj.penumbra_y_offset));
}

SERIALIZE_INLINE(light::shadowmap_params::vsm_impl_params)
{
    try_serialize(ar, ser20::make_nvp("min_variance", obj.min_variance));
    try_serialize(ar, ser20::make_nvp("depth_multiplier", obj.depth_multiplier));
    try_serialize(ar, ser20::make_nvp("do_blur", obj.do_blur));
    try_serialize(ar, ser20::make_nvp("blur_x_offset", obj.blur_x_offset));
    try_serialize(ar, ser20::make_nvp("blur_y_offset", obj.blur_y_offset));
}

SERIALIZE_INLINE(light::shadowmap_params::esm_impl_params)
{
    try_serialize(ar, ser20::make_nvp("hardness", obj.hardness));
    try_serialize(ar, ser20::make_nvp("depth_multiplier", obj.depth_multiplier));
    try_serialize(ar, ser20::make_nvp("do_blur", obj.do_blur));
    try_serialize(ar, ser20::make_nvp("blur_x_offset", obj.blur_x_offset));
    try_serialize(ar, ser20::make_nvp("blur_y_offset", obj.blur_y_offset));
}

SAVE(light::shadowmap_params)
{
    try_save(ar, ser20::make_nvp("type", obj.type));
    try_save(ar, ser20::make_nvp("depth", obj.depth));
    try_save(ar, ser20::make_nvp("resolution", obj.resolution));
    try_save(ar, ser20::make_nvp("strength", obj.strength));
    try_save(ar, ser20::make_nvp("depth_bias_texels", obj.bias));
    try_save(ar, ser20::make_nvp("slope_bias_texels", obj.slope_bias));
    try_save(ar, ser20::make_nvp("normal_bias_texels", obj.normal_bias));
    try_save(ar, ser20::make_nvp("near_plane", obj.near_plane));
    try_save(ar, ser20::make_nvp("far_plane", obj.far_plane));
    try_save(ar, ser20::make_nvp("show_coverage", obj.show_coverage));

    // The settings of the filter in use, under the name of its member.
    switch(obj.type)
    {
        case sm_impl::hard:
            try_save(ar, ser20::make_nvp("hard", obj.hard));
            break;
        case sm_impl::pcf:
            try_save(ar, ser20::make_nvp("pcf", obj.pcf));
            break;
        case sm_impl::pcss:
            try_save(ar, ser20::make_nvp("pcss", obj.pcss));
            break;
        case sm_impl::vsm:
            try_save(ar, ser20::make_nvp("vsm", obj.vsm));
            break;
        case sm_impl::esm:
            try_save(ar, ser20::make_nvp("esm", obj.esm));
            break;
        default:
            break;
    }
}
SAVE_INSTANTIATE(light::shadowmap_params, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::shadowmap_params, ser20::oarchive_binary_t);

// "occluder_thickness" replaced "thickness" together with the hit model: documents carrying the
// old window value load the new default.
SAVE(light::contact_shadow_params)
{
    try_save(ar, ser20::make_nvp("enabled", obj.enabled));
    try_save(ar, ser20::make_nvp("ray_length", obj.ray_length));
    try_save(ar, ser20::make_nvp("occluder_thickness", obj.occluder_thickness));
    try_save(ar, ser20::make_nvp("max_distance", obj.max_distance));
    try_save(ar, ser20::make_nvp("opacity", obj.opacity));
}
SAVE_INSTANTIATE(light::contact_shadow_params, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light::contact_shadow_params, ser20::oarchive_binary_t);

namespace
{
/// What point and spot lights have in common that a directional light has not.
template<typename Archive>
void save_local_light_values(Archive& ar, const light& obj)
{
    try_save(ar, ser20::make_nvp("source_radius", obj.source_radius));
    try_save(ar, ser20::make_nvp("source_length", obj.source_length));
    try_save(ar, ser20::make_nvp("max_draw_distance", obj.max_draw_distance));
    try_save(ar, ser20::make_nvp("draw_distance_fade", obj.draw_distance_fade));
}

template<typename Archive>
void load_local_light_values(Archive& ar, light& obj)
{
    try_load(ar, ser20::make_nvp("source_radius", obj.source_radius));
    try_load(ar, ser20::make_nvp("source_length", obj.source_length));
    try_load(ar, ser20::make_nvp("max_draw_distance", obj.max_draw_distance));
    try_load(ar, ser20::make_nvp("draw_distance_fade", obj.draw_distance_fade));
}
} // namespace

SAVE(light)
{
    try_save(ar, ser20::make_nvp("type", obj.type));
    try_save(ar, ser20::make_nvp("intensity", obj.intensity));
    try_save(ar, ser20::make_nvp("indirect_intensity", obj.indirect_intensity));
    try_save(ar, ser20::make_nvp("volumetric_intensity", obj.volumetric_intensity));
    try_save(ar, ser20::make_nvp("color", obj.color));
    try_save(ar, ser20::make_nvp("use_temperature", obj.use_temperature));
    try_save(ar, ser20::make_nvp("temperature", obj.temperature));
    try_save(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));

    try_save(ar, ser20::make_nvp("shadow_params", obj.shadow_params));
    try_save(ar, ser20::make_nvp("contact_shadow", obj.contact_shadow));

    if(obj.type == light_type::spot)
    {
        try_save(ar, ser20::make_nvp("spot_data", obj.spot_data));
        try_save(ar, ser20::make_nvp("spot_shadow_params", obj.spot_shadow_params));
        save_local_light_values(ar, obj);
    }
    else if(obj.type == light_type::point)
    {
        try_save(ar, ser20::make_nvp("point_data", obj.point_data));
        try_save(ar, ser20::make_nvp("point_shadow_params", obj.point_shadow_params));
        save_local_light_values(ar, obj);
    }
    else if(obj.type == light_type::directional)
    {
        try_save(ar, ser20::make_nvp("directional_data", obj.directional_data));
        try_save(ar, ser20::make_nvp("directional_shadow_params", obj.directional_shadow_params));
    }
}
SAVE_INSTANTIATE(light, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(light, ser20::oarchive_binary_t);

LOAD(light::spot_shadowmap_params)
{
}
LOAD_INSTANTIATE(light::spot_shadowmap_params, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::spot_shadowmap_params, ser20::oarchive_binary_t);

LOAD(light::spot)
{
    try_load(ar, ser20::make_nvp("range", obj.range));
    try_load(ar, ser20::make_nvp("inner_angle", obj.inner_angle));
    try_load(ar, ser20::make_nvp("outer_angle", obj.outer_angle));
}
LOAD_INSTANTIATE(light::spot, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::spot, ser20::oarchive_binary_t);

LOAD(light::point_shadowmap_params)
{
    try_load(ar, ser20::make_nvp("fov_x_adjust", obj.fov_x_adjust));
    try_load(ar, ser20::make_nvp("fov_y_adjust", obj.fov_y_adjust));
    try_load(ar, ser20::make_nvp("stencil_pack", obj.stencil_pack));
}
LOAD_INSTANTIATE(light::point_shadowmap_params, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::point_shadowmap_params, ser20::oarchive_binary_t);

LOAD(light::point)
{
    try_load(ar, ser20::make_nvp("range", obj.range));
}
LOAD_INSTANTIATE(light::point, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::point, ser20::oarchive_binary_t);

LOAD(light::directional_shadowmap_params)
{
    // Documents that hold the cascade count under the key it had before. A document with a split distribution
    // instead of split ends is converted by the light's load, which knows the Near Plane and the Shadow Distance.
    try_load_former(ar, "splits", ser20::make_nvp("num_splits", obj.num_splits));
    try_load(ar, ser20::make_nvp("splits", obj.num_splits));
    try_load(ar, ser20::make_nvp("split_1", obj.split_1));
    try_load(ar, ser20::make_nvp("split_2", obj.split_2));
    try_load(ar, ser20::make_nvp("split_3", obj.split_3));
    try_load(ar, ser20::make_nvp("last_border", obj.last_border));
    try_load(ar, ser20::make_nvp("stabilize", obj.stabilize));
}
LOAD_INSTANTIATE(light::directional_shadowmap_params, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::directional_shadowmap_params, ser20::oarchive_binary_t);

LOAD(light::directional)
{
}
LOAD_INSTANTIATE(light::directional, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::directional, ser20::oarchive_binary_t);

namespace
{
// Documents that hold a filter's settings beside the filter type, each key starting with the filter's name. They
// are read under the paths the filter's group gives them, so a statement about a setting covers them too.
template<typename Archive>
void load_pcf_beside_type(Archive& ar, light::shadowmap_params::pcf_impl_params& pcf)
{
    const serialization::path_segment_guard group("pcf");
    try_load_former(ar, "x_offset", ser20::make_nvp("pcf_x_offset", pcf.x_offset));
    try_load_former(ar, "y_offset", ser20::make_nvp("pcf_y_offset", pcf.y_offset));
}

template<typename Archive>
void load_pcss_beside_type(Archive& ar, light::shadowmap_params::pcss_impl_params& pcss)
{
    const serialization::path_segment_guard group("pcss");
    try_load_former(ar, "penumbra_x_offset", ser20::make_nvp("pcss_penumbra_x_offset", pcss.penumbra_x_offset));
    try_load_former(ar, "penumbra_y_offset", ser20::make_nvp("pcss_penumbra_y_offset", pcss.penumbra_y_offset));
}

template<typename Archive>
void load_vsm_beside_type(Archive& ar, light::shadowmap_params::vsm_impl_params& vsm)
{
    const serialization::path_segment_guard group("vsm");
    try_load_former(ar, "min_variance", ser20::make_nvp("vsm_min_variance", vsm.min_variance));
    try_load_former(ar, "depth_multiplier", ser20::make_nvp("vsm_depth_multiplier", vsm.depth_multiplier));
    try_load_former(ar, "do_blur", ser20::make_nvp("vsm_do_blur", vsm.do_blur));
    try_load_former(ar, "blur_x_offset", ser20::make_nvp("vsm_blur_x_offset", vsm.blur_x_offset));
    try_load_former(ar, "blur_y_offset", ser20::make_nvp("vsm_blur_y_offset", vsm.blur_y_offset));
}

/// What a directional light saved with a split distribution holds of its cascade layout: the distribution, and whether
/// the document has split ends too.
struct light_former_cascade_split
{
    float distribution = 0.0f;
    bool has_distribution = false;
    bool has_split_ends = false;
};

template<typename Archive>
void LOAD_FUNCTION_NAME(Archive& ar, light_former_cascade_split& obj)
{
    obj.has_distribution = try_load(ar, ser20::make_nvp("distribution", obj.distribution)) ||
                           try_load(ar, ser20::make_nvp("split_distribution", obj.distribution));
    float split = 0.0f;
    obj.has_split_ends = try_load(ar, ser20::make_nvp("split_1", split));
}

/// Gives @p cascades the split ends a practical split with @p former's distribution put between the light's Near Plane
/// @p near_plane and Shadow Distance @p far_plane, so a light saved with a distribution keeps its cascades. Ends a light
/// with fewer cascades does not use go halfway to the Shadow Distance from the one before.
void convert_light_former_cascade_split(const light_former_cascade_split& former,
                                        float near_plane,
                                        float far_plane,
                                        light::directional_shadowmap_params& cascades)
{
    const std::uint32_t count = std::clamp(std::uint32_t(cascades.num_splits), std::uint32_t(1), shadow::max_cascade_count);
    float* ends[] = {&cascades.split_1, &cascades.split_2, &cascades.split_3};
    float previous = near_plane;
    for(std::uint32_t index = 0; index < std::size(ends); ++index)
    {
        const float end = index + 1 < count
                              ? shadow::get_practical_split_depth(near_plane, far_plane, former.distribution, index, count)
                              : previous + (far_plane - previous) * 0.5f;
        *ends[index] = end;
        previous = end;
    }
}

template<typename Archive>
void load_esm_beside_type(Archive& ar, light::shadowmap_params::esm_impl_params& esm)
{
    const serialization::path_segment_guard group("esm");
    try_load_former(ar, "hardness", ser20::make_nvp("esm_hardness", esm.hardness));
    try_load_former(ar, "depth_multiplier", ser20::make_nvp("esm_depth_multiplier", esm.depth_multiplier));
    try_load_former(ar, "do_blur", ser20::make_nvp("esm_do_blur", esm.do_blur));
    try_load_former(ar, "blur_x_offset", ser20::make_nvp("esm_blur_x_offset", esm.blur_x_offset));
    try_load_former(ar, "blur_y_offset", ser20::make_nvp("esm_blur_y_offset", esm.blur_y_offset));
}
} // namespace

LOAD(light::shadowmap_params)
{
    try_load(ar, ser20::make_nvp("type", obj.type));
    try_load(ar, ser20::make_nvp("depth", obj.depth));
    try_load(ar, ser20::make_nvp("resolution", obj.resolution));
    try_load(ar, ser20::make_nvp("strength", obj.strength));
    // The biases are keyed by their unit. Documents written before the texel model stored
    // "bias" / "normal_bias" in normalized depth of the packed RGBA8 maps and in world units;
    // those values have no meaning here and are deliberately not read, so the defaults apply.
    try_load(ar, ser20::make_nvp("depth_bias_texels", obj.bias));
    try_load(ar, ser20::make_nvp("slope_bias_texels", obj.slope_bias));
    try_load(ar, ser20::make_nvp("normal_bias_texels", obj.normal_bias));
    try_load(ar, ser20::make_nvp("near_plane", obj.near_plane));
    try_load(ar, ser20::make_nvp("far_plane", obj.far_plane));
    try_load(ar, ser20::make_nvp("show_coverage", obj.show_coverage));

    // The settings of the filter in use: its group, or the keys beside the type in a document without groups.
    switch(obj.type)
    {
        case sm_impl::hard:
            try_load(ar, ser20::make_nvp("hard", obj.hard));
            break;
        case sm_impl::pcf:
            if(!try_load(ar, ser20::make_nvp("pcf", obj.pcf)))
            {
                load_pcf_beside_type(ar, obj.pcf);
            }
            break;
        case sm_impl::pcss:
            if(!try_load(ar, ser20::make_nvp("pcss", obj.pcss)))
            {
                load_pcss_beside_type(ar, obj.pcss);
            }
            break;
        case sm_impl::vsm:
            if(!try_load(ar, ser20::make_nvp("vsm", obj.vsm)))
            {
                load_vsm_beside_type(ar, obj.vsm);
            }
            break;
        case sm_impl::esm:
            if(!try_load(ar, ser20::make_nvp("esm", obj.esm)))
            {
                load_esm_beside_type(ar, obj.esm);
            }
            break;
        default:
            break;
    }
}
LOAD_INSTANTIATE(light::shadowmap_params, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::shadowmap_params, ser20::oarchive_binary_t);

LOAD(light::contact_shadow_params)
{
    try_load(ar, ser20::make_nvp("enabled", obj.enabled));
    try_load(ar, ser20::make_nvp("ray_length", obj.ray_length));
    try_load(ar, ser20::make_nvp("occluder_thickness", obj.occluder_thickness));
    try_load(ar, ser20::make_nvp("max_distance", obj.max_distance));
    try_load(ar, ser20::make_nvp("opacity", obj.opacity));
}
LOAD_INSTANTIATE(light::contact_shadow_params, ser20::oarchive_associative_t);
LOAD_INSTANTIATE(light::contact_shadow_params, ser20::oarchive_binary_t);

LOAD(light)
{
    try_load(ar, ser20::make_nvp("type", obj.type));
    try_load(ar, ser20::make_nvp("intensity", obj.intensity));
    try_load(ar, ser20::make_nvp("indirect_intensity", obj.indirect_intensity));
    try_load(ar, ser20::make_nvp("volumetric_intensity", obj.volumetric_intensity));
    try_load(ar, ser20::make_nvp("color", obj.color));
    try_load(ar, ser20::make_nvp("use_temperature", obj.use_temperature));
    try_load(ar, ser20::make_nvp("temperature", obj.temperature));
    try_load(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_load(ar, ser20::make_nvp("shadow_params", obj.shadow_params));
    try_load(ar, ser20::make_nvp("contact_shadow", obj.contact_shadow));

    if(obj.type == light_type::spot)
    {
        try_load(ar, ser20::make_nvp("spot_data", obj.spot_data));
        try_load(ar, ser20::make_nvp("spot_shadow_params", obj.spot_shadow_params));
        load_local_light_values(ar, obj);
    }
    else if(obj.type == light_type::point)
    {
        try_load(ar, ser20::make_nvp("point_data", obj.point_data));
        try_load(ar, ser20::make_nvp("point_shadow_params", obj.point_shadow_params));
        load_local_light_values(ar, obj);
    }
    else if(obj.type == light_type::directional)
    {
        try_load(ar, ser20::make_nvp("directional_data", obj.directional_data));
        try_load(ar, ser20::make_nvp("directional_shadow_params", obj.directional_shadow_params));
        // A light saved with a split distribution: its cascades end where that distribution put them.
        light_former_cascade_split former;
        if(try_load(ar, ser20::make_nvp("directional_shadow_params", former)) && former.has_distribution &&
           !former.has_split_ends)
        {
            convert_light_former_cascade_split(former,
                                               obj.shadow_params.near_plane,
                                               obj.shadow_params.far_plane,
                                               obj.directional_shadow_params);
        }
    }
}
LOAD_INSTANTIATE(light, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(light, ser20::iarchive_binary_t);
} // namespace unravel
