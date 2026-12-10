#include "nav_settings.hpp"

#include <engine/meta/core/math/vector.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/string.hpp>

namespace unravel
{

REFLECT(nav_agent_type)
{
    entt::meta_factory<nav_agent_type>{}
        .type("nav_agent_type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_agent_type"},
            entt::attribute{"pretty_name", "Agent Type"},
        })
        .data<&nav_agent_type::name>("name"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "name"},
            entt::attribute{"pretty_name", "Name"},
            entt::attribute{"tooltip", "What volumes, areas and agents call this size of walker. Each type has a mesh of "
                                       "its own, and its name finds its tiles in a baked file."},
        })
        .data<&nav_agent_type::radius>("radius"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radius"},
            entt::attribute{"pretty_name", "Radius"},
            entt::attribute{"min", 0.05f},
            entt::attribute{"max", 10.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "How far, in metres, the mesh keeps from walls and drops: the walker's half width."},
        })
        .data<&nav_agent_type::height>("height"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height"},
            entt::attribute{"pretty_name", "Height"},
            entt::attribute{"min", 0.1f},
            entt::attribute{"max", 20.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "The least room under a ceiling, in metres, that the walker passes through."},
        })
        .data<&nav_agent_type::step_height>("step_height"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "step_height"},
            entt::attribute{"pretty_name", "Step Height"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 5.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "The highest step, in metres, walked up or down without a link: stairs and kerbs."},
        })
        .data<&nav_agent_type::max_slope>("max_slope"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_slope"},
            entt::attribute{"pretty_name", "Max Slope"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 89.0f},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The steepest ground walked, in degrees from level."},
        })
        .data<&nav_agent_type::generate_links>("generate_links"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "generate_links"},
            entt::attribute{"pretty_name", "Generate Links"},
            entt::attribute{"tooltip", "Whether the tile builds add links where the walker can drop off a ledge or jump "
                                       "a gap. The Path Probe's Links mode shows the places a link was not made, and "
                                       "why."},
        })
        .data<&nav_agent_type::max_drop>("max_drop"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_drop"},
            entt::attribute{"pretty_name", "Max Drop"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 50.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The deepest drop, in metres, that a generated link steps off. Used with Generate "
                                       "Links."},
        })
        .data<&nav_agent_type::max_jump>("max_jump"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_jump"},
            entt::attribute{"pretty_name", "Max Jump"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 20.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "The widest gap, in metres, that a generated link jumps between ground of the same "
                                       "height. 0 makes no jumps. Used with Generate Links."},
        });
}

SAVE(nav_agent_type)
{
    try_save(ar, ser20::make_nvp("name", obj.name));
    try_save(ar, ser20::make_nvp("radius", obj.radius));
    try_save(ar, ser20::make_nvp("height", obj.height));
    try_save(ar, ser20::make_nvp("step_height", obj.step_height));
    try_save(ar, ser20::make_nvp("max_slope", obj.max_slope));
    try_save(ar, ser20::make_nvp("generate_links", obj.generate_links));
    try_save(ar, ser20::make_nvp("max_drop", obj.max_drop));
    try_save(ar, ser20::make_nvp("max_jump", obj.max_jump));
}
SAVE_INSTANTIATE(nav_agent_type, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_agent_type, ser20::oarchive_binary_t);

LOAD(nav_agent_type)
{
    try_load(ar, ser20::make_nvp("name", obj.name));
    try_load(ar, ser20::make_nvp("radius", obj.radius));
    try_load(ar, ser20::make_nvp("height", obj.height));
    try_load(ar, ser20::make_nvp("step_height", obj.step_height));
    try_load(ar, ser20::make_nvp("max_slope", obj.max_slope));
    try_load(ar, ser20::make_nvp("generate_links", obj.generate_links));
    try_load(ar, ser20::make_nvp("max_drop", obj.max_drop));
    try_load(ar, ser20::make_nvp("max_jump", obj.max_jump));
}
LOAD_INSTANTIATE(nav_agent_type, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_agent_type, ser20::iarchive_binary_t);

REFLECT(nav_area_type)
{
    entt::meta_factory<nav_area_type>{}
        .type("nav_area_type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_area_type"},
            entt::attribute{"pretty_name", "Area"},
        })
        .data<&nav_area_type::name>("name"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "name"},
            entt::attribute{"pretty_name", "Name"},
            entt::attribute{"tooltip", "What Nav Areas and filters call this kind of ground."},
        })
        .data<&nav_area_type::cost>("cost"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cost"},
            entt::attribute{"pretty_name", "Cost"},
            entt::attribute{"min", 1.0f},
            entt::attribute{"max", 1000.0f},
            entt::attribute{"step", 0.1f},
            entt::attribute{"tooltip", "What a metre of this ground costs a path, against 1 for plain ground. Paths take "
                                       "the cheapest way, so a cost of 3 makes a walker go up to three times as far around "
                                       "it."},
        })
        .data<&nav_area_type::color>("color"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "color"},
            entt::attribute{"pretty_name", "Color"},
            entt::attribute{"tooltip", "The colour of this ground in the editor's navigation overlay."},
        });
}

SAVE(nav_area_type)
{
    try_save(ar, ser20::make_nvp("name", obj.name));
    try_save(ar, ser20::make_nvp("cost", obj.cost));
    try_save(ar, ser20::make_nvp("color", obj.color));
}
SAVE_INSTANTIATE(nav_area_type, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_area_type, ser20::oarchive_binary_t);

LOAD(nav_area_type)
{
    try_load(ar, ser20::make_nvp("name", obj.name));
    try_load(ar, ser20::make_nvp("cost", obj.cost));
    try_load(ar, ser20::make_nvp("color", obj.color));
}
LOAD_INSTANTIATE(nav_area_type, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_area_type, ser20::iarchive_binary_t);

REFLECT(nav_agent_type_mask)
{
    entt::meta_factory<nav_agent_type_mask>{}
        .type("nav_agent_type_mask"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_agent_type_mask"},
            entt::attribute{"pretty_name", "Agent Types"},
        })
        .data<&nav_agent_type_mask::bits>("bits"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bits"},
            entt::attribute{"pretty_name", "Bits"},
        });
}

SAVE(nav_agent_type_mask)
{
    try_save(ar, ser20::make_nvp("bits", obj.bits));
}
SAVE_INSTANTIATE(nav_agent_type_mask, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_agent_type_mask, ser20::oarchive_binary_t);

LOAD(nav_agent_type_mask)
{
    try_load(ar, ser20::make_nvp("bits", obj.bits));
}
LOAD_INSTANTIATE(nav_agent_type_mask, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_agent_type_mask, ser20::iarchive_binary_t);

REFLECT(nav_area_ref)
{
    entt::meta_factory<nav_area_ref>{}
        .type("nav_area_ref"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_area_ref"},
            entt::attribute{"pretty_name", "Area"},
        })
        .data<&nav_area_ref::index>("index"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "index"},
            entt::attribute{"pretty_name", "Index"},
        });
}

SAVE(nav_area_ref)
{
    try_save(ar, ser20::make_nvp("index", obj.index));
}
SAVE_INSTANTIATE(nav_area_ref, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_area_ref, ser20::oarchive_binary_t);

LOAD(nav_area_ref)
{
    try_load(ar, ser20::make_nvp("index", obj.index));
}
LOAD_INSTANTIATE(nav_area_ref, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_area_ref, ser20::iarchive_binary_t);

REFLECT(nav_agent_type_ref)
{
    entt::meta_factory<nav_agent_type_ref>{}
        .type("nav_agent_type_ref"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "nav_agent_type_ref"},
            entt::attribute{"pretty_name", "Agent Type"},
        })
        .data<&nav_agent_type_ref::index>("index"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "index"},
            entt::attribute{"pretty_name", "Index"},
        });
}

SAVE(nav_agent_type_ref)
{
    try_save(ar, ser20::make_nvp("index", obj.index));
}
SAVE_INSTANTIATE(nav_agent_type_ref, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(nav_agent_type_ref, ser20::oarchive_binary_t);

LOAD(nav_agent_type_ref)
{
    try_load(ar, ser20::make_nvp("index", obj.index));
}
LOAD_INSTANTIATE(nav_agent_type_ref, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(nav_agent_type_ref, ser20::iarchive_binary_t);

} // namespace unravel
