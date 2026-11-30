#include "wind_component.hpp"
#include <engine/ecs/components/basic_component.h>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{
REFLECT(wind_component)
{
    entt::meta_factory<wind_component>{}
        .type("wind_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "wind_component"},
            entt::attribute{"category", "Rendering"},
            entt::attribute{"pretty_name", "Wind"},
        })
        .func<&component_meta<wind_component>::exists>("component_exists"_hs)
        .func<&component_meta<wind_component>::add>("component_add"_hs)
        .func<&component_meta<wind_component>::save>("component_save"_hs)
        .func<&component_meta<wind_component>::load>("component_load"_hs)
        .func<&component_meta<wind_component>::remove>("component_remove"_hs)
        .data<&wind_component::direction>("direction"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "direction"},
            entt::attribute{"pretty_name", "Direction"},
            entt::attribute{"tooltip", "The way the wind blows toward on the ground, in degrees: 0 is +X and 90 is +Z, as the clouds' wind."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 360.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&wind_component::speed>("speed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "speed"},
            entt::attribute{"pretty_name", "Speed"},
            entt::attribute{"tooltip", "Metres a second: 2 is a light breeze that stirs grass, 6 a fresh one that sways shrubs, 12 a strong wind that bends trees."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 40.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&wind_component::gust_strength>("gust_strength"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "gust_strength"},
            entt::attribute{"pretty_name", "Gust Strength"},
            entt::attribute{"tooltip", "How much stronger the gusts blow than the wind between them, from steady to gusts twice as strong."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&wind_component::gust_size>("gust_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "gust_size"},
            entt::attribute{"pretty_name", "Gust Size"},
            entt::attribute{"tooltip", "Metres across a gust: the width of the waves that roll over grass with the wind."},
            entt::attribute{"min", 1.0f},
            entt::attribute{"max", 500.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&wind_component::turbulence>("turbulence"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "turbulence"},
            entt::attribute{"pretty_name", "Turbulence"},
            entt::attribute{"tooltip", "How much leaves and blades flutter, from still to restless."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        });
}

SAVE(wind_component)
{
    try_save(ar, ser20::make_nvp("direction", obj.direction));
    try_save(ar, ser20::make_nvp("speed", obj.speed));
    try_save(ar, ser20::make_nvp("gust_strength", obj.gust_strength));
    try_save(ar, ser20::make_nvp("gust_size", obj.gust_size));
    try_save(ar, ser20::make_nvp("turbulence", obj.turbulence));
}
SAVE_INSTANTIATE(wind_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(wind_component, ser20::oarchive_binary_t);

LOAD(wind_component)
{
    try_load(ar, ser20::make_nvp("direction", obj.direction));
    try_load(ar, ser20::make_nvp("speed", obj.speed));
    try_load(ar, ser20::make_nvp("gust_strength", obj.gust_strength));
    try_load(ar, ser20::make_nvp("gust_size", obj.gust_size));
    try_load(ar, ser20::make_nvp("turbulence", obj.turbulence));
}
LOAD_INSTANTIATE(wind_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(wind_component, ser20::iarchive_binary_t);
} // namespace unravel
