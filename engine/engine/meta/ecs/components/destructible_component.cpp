#include "destructible_component.hpp"
#include <engine/ecs/prefab.h>
#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/layers/layer_mask.hpp>
#include <engine/meta/physics/destructible.hpp>
#include <engine/meta/physics/physics_material.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{

REFLECT(destructible_anchors)
{
    entt::meta_factory<destructible_anchors>{}
        .type("destructible_anchors"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "destructible_anchors"},
            entt::attribute{"pretty_name", "Destructible Anchors"},
        })
        .data<destructible_anchors::none>("none"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "none"},
            entt::attribute{"pretty_name", "None"},
            entt::attribute{"tooltip", "Nothing holds the object: it falls and tumbles as one body until it breaks."},
        })
        .data<destructible_anchors::bottom>("bottom"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bottom"},
            entt::attribute{"pretty_name", "Bottom"},
            entt::attribute{"tooltip",
                            "The pieces at the bottom of the object hold where they stand, so a wall stands until "
                            "what holds it up is broken."},
        })
        .data<destructible_anchors::static_contact>("static_contact"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "static_contact"},
            entt::attribute{"pretty_name", "Static Contact"},
            entt::attribute{"tooltip",
                            "The pieces that touch static colliders or terrain hold where they stand, so a beam stays "
                            "between the walls it rests on."},
        });
}

REFLECT(destructible_component)
{
    entt::meta_factory<destructible_component>{}
        .type("destructible_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "destructible_component"},
            entt::attribute{"category", "Physics"},
            entt::attribute{"pretty_name", "Destructible"},
            entt::attribute{"tooltip",
                            "Breaks the model on this entity into the pieces of a Destructible asset when it is hit "
                            "hard enough. Whole, it costs what a static model costs. Make the asset with Make "
                            "Destructible on the model in the Content Browser."},
        })
        .func<&component_meta<destructible_component>::exists>("component_exists"_hs)
        .func<&component_meta<destructible_component>::add>("component_add"_hs)
        .func<&component_meta<destructible_component>::remove>("component_remove"_hs)
        .func<&component_meta<destructible_component>::save>("component_save"_hs)
        .func<&component_meta<destructible_component>::load>("component_load"_hs)
        .data<&destructible_component::set_asset, &destructible_component::get_asset>("asset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "asset"},
            entt::attribute{"pretty_name", "Destructible"},
            entt::attribute{"tooltip",
                            "The pieces the object breaks into: a Destructible asset made from the model this entity "
                            "draws."},
        })
        .data<&destructible_component::set_mass, &destructible_component::get_mass>("mass"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mass"},
            entt::attribute{"pretty_name", "Mass"},
            entt::attribute{"tooltip", "Kilograms of the whole object. Each piece weighs its share by its size."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.5f},
        })
        .data<&destructible_component::set_material, &destructible_component::get_material>("material"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "material"},
            entt::attribute{"pretty_name", "Material"},
            entt::attribute{"tooltip",
                            "Friction, bounce, and Fracture Strength: how much the bonds between pieces take before "
                            "they break. Without one the object breaks at a Fracture Strength of 1000."},
        })
        .data<&destructible_component::set_anchors, &destructible_component::get_anchors>("anchors"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "anchors"},
            entt::attribute{"pretty_name", "Anchors"},
            entt::attribute{"tooltip",
                            "What holds the object where it stands. Pieces that lose their way to a held piece fall "
                            "away."},
        })
        .data<&destructible_component::set_anchor_height, &destructible_component::get_anchor_height>("anchor_height"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "anchor_height"},
            entt::attribute{"pretty_name", "Anchor Height"},
            entt::attribute{"tooltip",
                            "With Bottom anchors: meters above the object's lowest point within which pieces hold."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&destructible_component::set_impact_damage, &destructible_component::get_impact_damage>("impact_damage"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impact_damage"},
            entt::attribute{"pretty_name", "Impact Damage"},
            entt::attribute{"tooltip",
                            "Things that hit the object damage it, by their mass and speed. Off, only scripts and "
                            "explosions break it."},
        })
        .data<&destructible_component::set_debris_delay, &destructible_component::get_debris_delay>("debris_delay"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "debris_delay"},
            entt::attribute{"pretty_name", "Debris Delay"},
            entt::attribute{"tooltip",
                            "Seconds a broken-off part lies still before it shrinks away. 0 keeps resting parts. The "
                            "part that keeps half the object's pieces or more is the object itself and never shrinks "
                            "away."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&destructible_component::set_debris_lifetime, &destructible_component::get_debris_lifetime>("debris_lifetime"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "debris_lifetime"},
            entt::attribute{"pretty_name", "Debris Lifetime"},
            entt::attribute{"tooltip",
                            "Seconds after which a broken-off part shrinks away even if it still moves. 0 keeps it "
                            "until it rests."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&destructible_component::set_debris_shrink_time, &destructible_component::get_debris_shrink_time>("debris_shrink_time"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "debris_shrink_time"},
            entt::attribute{"pretty_name", "Debris Shrink Time"},
            entt::attribute{"tooltip", "Seconds a part that is cleared away takes to shrink to nothing."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&destructible_component::set_small_debris_volume, &destructible_component::get_small_debris_volume>("small_debris_volume"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "small_debris_volume"},
            entt::attribute{"pretty_name", "Small Debris Volume"},
            entt::attribute{"tooltip",
                            "Cubic meters below which broken-off parts do not collide with each other, which keeps a "
                            "pile of small pieces cheap. They still collide with everything else."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.0001f},
        })
        .data<&destructible_component::set_include_layers, &destructible_component::get_include_layers>("include_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "include_layers"},
            entt::attribute{"pretty_name", "Include Layers"},
            entt::attribute{"tooltip", "The layers the pieces collide with."},
        })
        .data<&destructible_component::set_exclude_layers, &destructible_component::get_exclude_layers>("exclude_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "exclude_layers"},
            entt::attribute{"pretty_name", "Exclude Layers"},
            entt::attribute{"tooltip", "Layers the pieces do not collide with, even when they are included."},
        })
        .data<&destructible_component::set_break_effect, &destructible_component::get_break_effect>("break_effect"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "break_effect"},
            entt::attribute{"pretty_name", "Break Effect"},
            entt::attribute{"tooltip",
                            "A prefab placed where a part breaks off, such as dust or a sound. It is scaled by the "
                            "part's size in meters, so a part 1 m across shows it as it was made."},
        })
        .data<&destructible_component::set_break_effect_lifetime, &destructible_component::get_break_effect_lifetime>("break_effect_lifetime"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "break_effect_lifetime"},
            entt::attribute{"pretty_name", "Break Effect Lifetime"},
            entt::attribute{"tooltip",
                            "Seconds a break effect stays before it is removed. 0 leaves it to remove itself."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.5f},
        })
        .data<&destructible_component::set_break_event_min_mass, &destructible_component::get_break_event_min_mass>("break_event_min_mass"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "break_event_min_mass"},
            entt::attribute{"pretty_name", "Break Event Min Mass"},
            entt::attribute{"tooltip",
                            "Kilograms a broken-off part needs to raise OnBreak in scripts and show the break effect."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&destructible_component::set_interpolate, &destructible_component::get_interpolate>("interpolate"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "interpolate"},
            entt::attribute{"pretty_name", "Interpolate"},
            entt::attribute{"tooltip",
                            "Shows broken-off parts between their last two physics steps every frame, so they move "
                            "evenly at any frame rate."},
        })
        .data<nullptr, &destructible_component::is_intact>("is_intact"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "is_intact"},
            entt::attribute{"pretty_name", "Intact"},
            entt::attribute{"tooltip", "Whether no bond has broken yet. Breaking happens while playing only."},
        })
        .data<nullptr, &destructible_component::get_broken_bond_fraction>("broken_bond_fraction"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "broken_bond_fraction"},
            entt::attribute{"pretty_name", "Broken Bonds"},
            entt::attribute{"tooltip", "The share of the bonds between pieces that broke, from 0 to 1."},
        });
}

SAVE(destructible_component)
{
    try_save(ar, ser20::make_nvp("asset", obj.get_asset()));
    try_save(ar, ser20::make_nvp("mass", obj.get_mass()));
    try_save(ar, ser20::make_nvp("material", obj.get_material()));
    try_save(ar, ser20::make_nvp("anchors", obj.get_anchors()));
    try_save(ar, ser20::make_nvp("anchor_height", obj.get_anchor_height()));
    try_save(ar, ser20::make_nvp("impact_damage", obj.get_impact_damage()));
    try_save(ar, ser20::make_nvp("debris_delay", obj.get_debris_delay()));
    try_save(ar, ser20::make_nvp("debris_lifetime", obj.get_debris_lifetime()));
    try_save(ar, ser20::make_nvp("debris_shrink_time", obj.get_debris_shrink_time()));
    try_save(ar, ser20::make_nvp("small_debris_volume", obj.get_small_debris_volume()));
    try_save(ar, ser20::make_nvp("include_layers", obj.get_include_layers()));
    try_save(ar, ser20::make_nvp("exclude_layers", obj.get_exclude_layers()));
    try_save(ar, ser20::make_nvp("break_effect", obj.get_break_effect()));
    try_save(ar, ser20::make_nvp("break_effect_lifetime", obj.get_break_effect_lifetime()));
    try_save(ar, ser20::make_nvp("break_event_min_mass", obj.get_break_event_min_mass()));
    try_save(ar, ser20::make_nvp("interpolate", obj.get_interpolate()));
}
SAVE_INSTANTIATE(destructible_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible_component, ser20::oarchive_binary_t);

LOAD(destructible_component)
{
    asset_handle<destructible> asset;
    if(try_load(ar, ser20::make_nvp("asset", asset)))
    {
        obj.set_asset(asset);
    }
    float mass{0.0f};
    if(try_load(ar, ser20::make_nvp("mass", mass)))
    {
        obj.set_mass(mass);
    }
    asset_handle<physics_material> material;
    if(try_load(ar, ser20::make_nvp("material", material)))
    {
        obj.set_material(material);
    }
    destructible_anchors anchors{destructible_anchors::bottom};
    if(try_load(ar, ser20::make_nvp("anchors", anchors)))
    {
        obj.set_anchors(anchors);
    }
    float anchor_height{0.0f};
    if(try_load(ar, ser20::make_nvp("anchor_height", anchor_height)))
    {
        obj.set_anchor_height(anchor_height);
    }
    bool impact_damage{true};
    if(try_load(ar, ser20::make_nvp("impact_damage", impact_damage)))
    {
        obj.set_impact_damage(impact_damage);
    }
    float debris_delay{0.0f};
    if(try_load(ar, ser20::make_nvp("debris_delay", debris_delay)))
    {
        obj.set_debris_delay(debris_delay);
    }
    float debris_lifetime{0.0f};
    if(try_load(ar, ser20::make_nvp("debris_lifetime", debris_lifetime)))
    {
        obj.set_debris_lifetime(debris_lifetime);
    }
    float debris_shrink_time{0.0f};
    if(try_load(ar, ser20::make_nvp("debris_shrink_time", debris_shrink_time)))
    {
        obj.set_debris_shrink_time(debris_shrink_time);
    }
    float small_debris_volume{0.0f};
    if(try_load(ar, ser20::make_nvp("small_debris_volume", small_debris_volume)))
    {
        obj.set_small_debris_volume(small_debris_volume);
    }
    layer_mask include_layers;
    if(try_load(ar, ser20::make_nvp("include_layers", include_layers)))
    {
        obj.set_include_layers(include_layers);
    }
    layer_mask exclude_layers;
    if(try_load(ar, ser20::make_nvp("exclude_layers", exclude_layers)))
    {
        obj.set_exclude_layers(exclude_layers);
    }
    asset_handle<prefab> break_effect;
    if(try_load(ar, ser20::make_nvp("break_effect", break_effect)))
    {
        obj.set_break_effect(break_effect);
    }
    float break_effect_lifetime{0.0f};
    if(try_load(ar, ser20::make_nvp("break_effect_lifetime", break_effect_lifetime)))
    {
        obj.set_break_effect_lifetime(break_effect_lifetime);
    }
    float break_event_min_mass{0.0f};
    if(try_load(ar, ser20::make_nvp("break_event_min_mass", break_event_min_mass)))
    {
        obj.set_break_event_min_mass(break_event_min_mass);
    }
    bool interpolate{true};
    if(try_load(ar, ser20::make_nvp("interpolate", interpolate)))
    {
        obj.set_interpolate(interpolate);
    }
}
LOAD_INSTANTIATE(destructible_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible_component, ser20::iarchive_binary_t);

} // namespace unravel
