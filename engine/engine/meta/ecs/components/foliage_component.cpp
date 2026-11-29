#include "foliage_component.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/foliage/foliage_type.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/vector.hpp>

namespace unravel
{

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
        });
}

SAVE(foliage_component)
{
    try_save(ar, ser20::make_nvp("types", obj.get_types()));
    try_save(ar, ser20::make_nvp("instances", obj.get_store()));
    try_save(ar, ser20::make_nvp("density_scale", obj.get_density_scale()));
    try_save(ar, ser20::make_nvp("distance_scale", obj.get_distance_scale()));
    try_save(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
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
}
LOAD_INSTANTIATE(foliage_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_component, ser20::iarchive_binary_t);

} // namespace unravel
