#include "foliage_component.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/terrain/terrain_layers.h>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/vector.hpp>

namespace unravel
{

REFLECT(foliage_placement_mode)
{
    entt::meta_factory<foliage_placement_mode>{}
        .type("foliage_placement_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "foliage_placement_mode"},
            entt::attribute{"pretty_name", "Mode"},
        })
        .data<foliage_placement_mode::generated>("generated"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "generated"},
            entt::attribute{"pretty_name", "Generated"},
            entt::attribute{"tooltip", "Generate writes the rule's plants into the store, where they are saved and can be erased like painted ones. For trees, shrubs and rocks."},
        })
        .data<foliage_placement_mode::around_camera>("around_camera"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "around_camera"},
            entt::attribute{"pretty_name", "Around Camera"},
            entt::attribute{"tooltip", "The rule's plants grow around each view's camera as it moves, out to the type's Max Distance (60 metres without one), and are never stored. For grass, ferns, flowers and pebbles."},
        });
}

REFLECT(foliage_placement_rule)
{
    entt::meta_factory<foliage_placement_rule>{}
        .type("foliage_placement_rule"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "foliage_placement_rule"},
            entt::attribute{"pretty_name", "Rule"},
        })
        .data<&foliage_placement_rule::type>("type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "type"},
            entt::attribute{"pretty_name", "Type"},
            entt::attribute{"tooltip", "The Foliage Type the rule places. Its Scale Range, Random Yaw, Align To Normal and Sink place each plant, and Generate adds it to the Types."},
        })
        .data<&foliage_placement_rule::mode>("mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mode"},
            entt::attribute{"pretty_name", "Mode"},
            entt::attribute{"tooltip", "Generated writes the plants into the store with Generate. Around Camera grows them around each view's camera and never stores them."},
        })
        .data<&foliage_placement_rule::layer>("layer"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "layer"},
            entt::attribute{"pretty_name", "Layer"},
            entt::attribute{"min", 0u},
            entt::attribute{"max", uint32_t(MAX_TERRAIN_LAYERS - 1)},
            entt::attribute{"tooltip", "The terrain layer it grows on, counted from 0 in the terrain's Layers list. It grows as densely as the layer covers the ground."},
        })
        .data<&foliage_placement_rule::every_layer>("every_layer"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "every_layer"},
            entt::attribute{"pretty_name", "Every Layer"},
            entt::attribute{"tooltip", "It grows on the whole terrain, whatever is painted there, and Layer is not read."},
        })
        .data<&foliage_placement_rule::density>("density"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "density"},
            entt::attribute{"pretty_name", "Density"},
            entt::attribute{"tooltip", "Plants on 100 square metres where the layer covers the ground fully and the slope, the height and the clusters allow it."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", FOLIAGE_MAX_RULE_DENSITY},
            entt::attribute{"step", 0.1f},
        })
        .data<&foliage_placement_rule::slope>("slope"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "slope"},
            entt::attribute{"pretty_name", "Slope"},
            entt::attribute{"tooltip", "The slopes it grows on, in degrees from level ground: 0 is flat and 90 a cliff."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 90.0f},
        })
        .data<&foliage_placement_rule::height>("height"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height"},
            entt::attribute{"pretty_name", "Height"},
            entt::attribute{"tooltip", "The heights it grows between, in metres above the terrain's entity: above a lake's surface, below the snow line."},
            entt::attribute{"min", -FOLIAGE_RULE_HEIGHT_LIMIT},
            entt::attribute{"max", FOLIAGE_RULE_HEIGHT_LIMIT},
        })
        .data<&foliage_placement_rule::cluster_size>("cluster_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cluster_size"},
            entt::attribute{"pretty_name", "Cluster Size"},
            entt::attribute{"tooltip", "Metres across the clusters it grows in: groves, thickets, patches of flowers, scree fields. 0 spreads it evenly. Rules with the same Seed and Cluster Size share their clusters, so a forest's saplings can grow in its groves."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 2000.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&foliage_placement_rule::cluster_cover>("cluster_cover"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cluster_cover"},
            entt::attribute{"pretty_name", "Cluster Cover"},
            entt::attribute{"tooltip", "The share of the ground its clusters cover, from none of it to all of it. Rules that share their clusters nest by cover: a lower cover keeps to the heart of a higher one's clusters."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_placement_rule::outside_clusters>("outside_clusters"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "outside_clusters"},
            entt::attribute{"pretty_name", "Outside Clusters"},
            entt::attribute{"tooltip", "It grows on the ground its clusters leave bare instead of in them. With the Seed, Cluster Size and Cluster Cover of another rule it grows exactly where that rule does not, as meadow grass keeps out of a forest. A lower cover lets it reach into the other rule's fringe."},
        })
        .data<&foliage_placement_rule::seed>("seed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "seed"},
            entt::attribute{"pretty_name", "Seed"},
            entt::attribute{"tooltip", "Varies where it grows: two rules alike but for their seed grow in other places. Rules with the same seed and Cluster Size share their clusters, and a seed of its own gives a rule clusters of its own."},
        });
}

SAVE(foliage_placement_rule)
{
    try_save(ar, ser20::make_nvp("type", obj.type));
    try_save(ar, ser20::make_nvp("mode", obj.mode));
    try_save(ar, ser20::make_nvp("layer", obj.layer));
    try_save(ar, ser20::make_nvp("every_layer", obj.every_layer));
    try_save(ar, ser20::make_nvp("density", obj.density));
    try_save(ar, ser20::make_nvp("slope", obj.slope));
    try_save(ar, ser20::make_nvp("height", obj.height));
    try_save(ar, ser20::make_nvp("cluster_size", obj.cluster_size));
    try_save(ar, ser20::make_nvp("cluster_cover", obj.cluster_cover));
    try_save(ar, ser20::make_nvp("outside_clusters", obj.outside_clusters));
    try_save(ar, ser20::make_nvp("seed", obj.seed));
}
SAVE_INSTANTIATE(foliage_placement_rule, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_placement_rule, ser20::oarchive_binary_t);

LOAD(foliage_placement_rule)
{
    try_load(ar, ser20::make_nvp("type", obj.type));
    try_load(ar, ser20::make_nvp("mode", obj.mode));
    try_load(ar, ser20::make_nvp("layer", obj.layer));
    try_load(ar, ser20::make_nvp("every_layer", obj.every_layer));
    try_load(ar, ser20::make_nvp("density", obj.density));
    try_load(ar, ser20::make_nvp("slope", obj.slope));
    try_load(ar, ser20::make_nvp("height", obj.height));
    try_load(ar, ser20::make_nvp("cluster_size", obj.cluster_size));
    try_load(ar, ser20::make_nvp("cluster_cover", obj.cluster_cover));
    try_load(ar, ser20::make_nvp("outside_clusters", obj.outside_clusters));
    try_load(ar, ser20::make_nvp("seed", obj.seed));
}
LOAD_INSTANTIATE(foliage_placement_rule, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_placement_rule, ser20::iarchive_binary_t);

REFLECT(foliage_component)
{
    entt::meta_factory<foliage_component>{}
        .type("foliage_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "foliage_component"},
            entt::attribute{"category", "Rendering"},
            entt::attribute{"pretty_name", "Foliage"},
        })
        .func<&component_meta<foliage_component>::exists>("component_exists"_hs)
        .func<&component_meta<foliage_component>::add>("component_add"_hs)
        .func<&component_meta<foliage_component>::remove>("component_remove"_hs)
        .func<&component_meta<foliage_component>::save>("component_save"_hs)
        .func<&component_meta<foliage_component>::load>("component_load"_hs)
        .data<&foliage_component::set_types, &foliage_component::get_types>("types"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "types"},
            entt::attribute{"pretty_name", "Types"},
            entt::attribute{"tooltip", "The palette: the Foliage Types the instances are drawn as. The Scene view's foliage tool paints with them."},
            entt::attribute{"element_label", "Type"},
        })
        .data<&foliage_component::set_store, &foliage_component::get_store>("instances"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "instances"},
            entt::attribute{"pretty_name", "Instances"},
            entt::attribute{"tooltip", "The placed instances: a store the foliage tool writes in the project's data folder at its first stroke."},
        })
        .data<&foliage_component::set_density_scale, &foliage_component::get_density_scale>("density_scale"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "density_scale"},
            entt::attribute{"pretty_name", "Density Scale"},
            entt::attribute{"tooltip", "The share of the instances drawn. A lower density keeps exactly a part of the instances a higher one keeps, so thinning never moves a plant."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_component::set_distance_scale, &foliage_component::get_distance_scale>("distance_scale"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "distance_scale"},
            entt::attribute{"pretty_name", "Distance Scale"},
            entt::attribute{"tooltip", "Scales how far every type is drawn: 2 keeps each level of detail and the Cull Screen Size up to twice as far, 0.5 half as far."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"max", 100.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_component::casts_shadows>("casts_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "casts_shadows"},
            entt::attribute{"pretty_name", "Casts Shadows"},
            entt::attribute{"tooltip", "The instances cast shadows, where their types do."},
        })
        .data<&foliage_component::bodies_bend_plants>("bodies_bend_plants"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bodies_bend_plants"},
            entt::attribute{"pretty_name", "Bodies Bend Plants"},
            entt::attribute{"tooltip", "Characters and bodies lay the plants over as they pass while the game runs, as far as each type's Interaction says. Off, none of this component's plants lay over."},
        })
        .data<&foliage_component::plants_collide>("plants_collide"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "plants_collide"},
            entt::attribute{"pretty_name", "Plants Collide"},
            entt::attribute{"tooltip", "The plants collide with bodies near them while the physics runs, as each type's Collision says. Off, none of this component's plants collide."},
        })
        .data<&foliage_component::set_placement_rules, &foliage_component::get_placement_rules>("placement_rules"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "placement_rules"},
            entt::attribute{"pretty_name", "Placement Rules"},
            entt::attribute{"element_label", "Rule"},
            entt::attribute{"tooltip", "Rules that scatter Foliage Types over the Terrain of this entity or of its nearest parent with one, by its painted layers, slope and height, evenly or in clusters. Generated rules write their plants into the store with Generate, in place of the ones they wrote before, and painted plants stay. Around Camera rules grow theirs around each view's camera and never store them."},
        });
}

SAVE(foliage_component)
{
    try_save(ar, ser20::make_nvp("types", obj.get_types()));
    try_save(ar, ser20::make_nvp("instances", obj.get_store()));
    try_save(ar, ser20::make_nvp("density_scale", obj.get_density_scale()));
    try_save(ar, ser20::make_nvp("distance_scale", obj.get_distance_scale()));
    try_save(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_save(ar, ser20::make_nvp("placement_rules", obj.get_placement_rules()));
    try_save(ar, ser20::make_nvp("bodies_bend_plants", obj.bodies_bend_plants));
    try_save(ar, ser20::make_nvp("plants_collide", obj.plants_collide));
}
SAVE_INSTANTIATE(foliage_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_component, ser20::oarchive_binary_t);

LOAD(foliage_component)
{
    auto types = obj.get_types();
    if(try_load(ar, ser20::make_nvp("types", types)))
    {
        obj.set_types(types);
    }
    auto store = obj.get_store();
    if(try_load(ar, ser20::make_nvp("instances", store)))
    {
        obj.set_store(store);
    }
    float density = obj.get_density_scale();
    if(try_load(ar, ser20::make_nvp("density_scale", density)))
    {
        obj.set_density_scale(density);
    }
    float distance = obj.get_distance_scale();
    if(try_load(ar, ser20::make_nvp("distance_scale", distance)))
    {
        obj.set_distance_scale(distance);
    }
    try_load(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    auto rules = obj.get_placement_rules();
    if(try_load(ar, ser20::make_nvp("placement_rules", rules)))
    {
        obj.set_placement_rules(rules);
    }
    try_load(ar, ser20::make_nvp("bodies_bend_plants", obj.bodies_bend_plants));
    try_load(ar, ser20::make_nvp("plants_collide", obj.plants_collide));
}
LOAD_INSTANTIATE(foliage_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_component, ser20::iarchive_binary_t);

} // namespace unravel
