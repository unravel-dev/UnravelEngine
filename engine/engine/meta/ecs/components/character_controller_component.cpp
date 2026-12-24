#include "character_controller_component.hpp"
#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/layers/layer_mask.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{

REFLECT(character_controller_component)
{
    entt::meta_factory<character_controller_component>{}
        .type("character_controller_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "character_controller_component"},
            entt::attribute{"category", "Physics"},
            entt::attribute{"pretty_name", "Character Controller"},
        })
        .func<&component_meta<character_controller_component>::exists>("component_exists"_hs)
        .func<&component_meta<character_controller_component>::add>("component_add"_hs)
        .func<&component_meta<character_controller_component>::remove>("component_remove"_hs)
        .func<&component_meta<character_controller_component>::save>("component_save"_hs)
        .func<&component_meta<character_controller_component>::load>("component_load"_hs)
        .data<&character_controller_component::set_radius, &character_controller_component::get_radius>("radius"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radius"},
            entt::attribute{"pretty_name", "Radius"},
            entt::attribute{"tooltip", "The radius of the character capsule."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.1f},
        })
        .data<&character_controller_component::set_height, &character_controller_component::get_height>("height"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height"},
            entt::attribute{"pretty_name", "Height"},
            entt::attribute{"tooltip", "The total height of the character capsule."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.1f},
        })
        .data<&character_controller_component::set_center, &character_controller_component::get_center>("center"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "center"},
            entt::attribute{"pretty_name", "Center"},
            entt::attribute{"tooltip", "The center offset of the capsule relative to the entity transform."},
        })
        .data<&character_controller_component::set_step_height, &character_controller_component::get_step_height>("step_height"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "step_height"},
            entt::attribute{"pretty_name", "Step Offset"},
            entt::attribute{"tooltip", "Maximum height of obstacles the character can step over."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.05f},
        })
        .data<&character_controller_component::set_slope_limit, &character_controller_component::get_slope_limit>("slope_limit"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "slope_limit"},
            entt::attribute{"pretty_name", "Slope Limit"},
            entt::attribute{"tooltip", "Maximum slope angle in degrees the character can walk up."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 90.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&character_controller_component::set_skin_width, &character_controller_component::get_skin_width>("skin_width"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "skin_width"},
            entt::attribute{"pretty_name", "Skin Width"},
            entt::attribute{"tooltip", "Collision skin width around the character capsule."},
            entt::attribute{"min", 0.001f},
            entt::attribute{"step", 0.01f},
        })
        .data<&character_controller_component::set_gravity_scale, &character_controller_component::get_gravity_scale>("gravity_scale"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "gravity_scale"},
            entt::attribute{"pretty_name", "Gravity Scale"},
            entt::attribute{"tooltip", "Multiplier for world gravity applied to this controller."},
            entt::attribute{"step", 0.1f},
        })
        .data<&character_controller_component::set_collision_include_mask, &character_controller_component::get_collision_include_mask>("include_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "include_layers"},
            entt::attribute{"pretty_name", "Include Layers"},
            entt::attribute{"tooltip", "Layers to include when producing collisions."},
        })
        .data<&character_controller_component::set_collision_exclude_mask, &character_controller_component::get_collision_exclude_mask>("exclude_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "exclude_layers"},
            entt::attribute{"pretty_name", "Exclude Layers"},
            entt::attribute{"tooltip", "Layers to exclude when producing collisions."},
        })
        .data<nullptr, &character_controller_component::get_collision_mask>("collision_layers"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "collision_layers"},
            entt::attribute{"pretty_name", "Collision Layers"},
            entt::attribute{"tooltip", "Layers (Include - Exclude) used when producing collisions."},
        })
        .data<&character_controller_component::set_terminal_velocity, &character_controller_component::get_terminal_velocity>("terminal_velocity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terminal_velocity"},
            entt::attribute{"pretty_name", "Terminal Velocity"},
            entt::attribute{"tooltip", "Maximum downward fall speed in m/s. Default 55 (skydiver terminal velocity)."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&character_controller_component::set_linear_damping, &character_controller_component::get_linear_damping>("linear_damping"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "linear_damping"},
            entt::attribute{"pretty_name", "Linear Damping"},
            entt::attribute{"tooltip", "Damping applied to linear velocity each step. 0 = no damping, 1 = full damping."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.05f},
        })
        .data<&character_controller_component::set_push_strength, &character_controller_component::get_push_strength>("push_strength"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "push_strength"},
            entt::attribute{"pretty_name", "Push Strength"},
            entt::attribute{"tooltip", "The most force, in newtons, the character pushes dynamic bodies with when it walks into them. 500 slides a crate of about 80 kg over the floor, and lighter bodies move at walking speed. 0 pushes nothing."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 10.0f},
        })
        .data<&character_controller_component::set_knockback_friction, &character_controller_component::get_knockback_friction>("knockback_friction"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "knockback_friction"},
            entt::attribute{"pretty_name", "Knockback Friction"},
            entt::attribute{"tooltip", "How fast a sideways push from ApplyImpulse slows down on the ground, in m/s per second. At 20, a push of 6 m/s slides the character about 1 m. In the air the push keeps its speed."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&character_controller_component::set_interpolate, &character_controller_component::get_interpolate>("interpolate"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "interpolate"},
            entt::attribute{"pretty_name", "Interpolate"},
            entt::attribute{"tooltip", "Places the character between its last two physics steps every frame, so it moves evenly at any frame rate. It trails its physics position by at most one step."},
        })
        .data<nullptr, &character_controller_component::is_grounded>("is_grounded"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "is_grounded"},
            entt::attribute{"pretty_name", "Is Grounded"},
        })
        .data<nullptr, &character_controller_component::get_ground_entity>("ground_entity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ground_entity"},
            entt::attribute{"pretty_name", "Ground Entity"},
            entt::attribute{"tooltip", "The entity the character stands on while the game plays."},
        })
        .data<nullptr, &character_controller_component::get_ground_normal>("ground_normal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ground_normal"},
            entt::attribute{"pretty_name", "Ground Normal"},
            entt::attribute{"tooltip", "The direction the ground under the character faces. It is straight up in the air."},
        })
        .data<nullptr, &character_controller_component::can_jump>("can_jump"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "can_jump"},
            entt::attribute{"pretty_name", "Can Jump"},
        })
        .data<nullptr, &character_controller_component::get_velocity>("velocity"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "velocity"},
            entt::attribute{"pretty_name", "Velocity"},
        });
}

SAVE(character_controller_component)
{
    try_save(ar, ser20::make_nvp("radius", obj.get_radius()));
    try_save(ar, ser20::make_nvp("height", obj.get_height()));
    try_save(ar, ser20::make_nvp("center", obj.get_center()));
    try_save(ar, ser20::make_nvp("step_height", obj.get_step_height()));
    try_save(ar, ser20::make_nvp("slope_limit", obj.get_slope_limit()));
    try_save(ar, ser20::make_nvp("skin_width", obj.get_skin_width()));
    try_save(ar, ser20::make_nvp("gravity_scale", obj.get_gravity_scale()));
    try_save(ar, ser20::make_nvp("include_layers", obj.get_collision_include_mask()));
    try_save(ar, ser20::make_nvp("exclude_layers", obj.get_collision_exclude_mask()));
    try_save(ar, ser20::make_nvp("terminal_velocity", obj.get_terminal_velocity()));
    try_save(ar, ser20::make_nvp("linear_damping", obj.get_linear_damping()));
    try_save(ar, ser20::make_nvp("push_strength", obj.get_push_strength()));
    try_save(ar, ser20::make_nvp("knockback_friction", obj.get_knockback_friction()));
    try_save(ar, ser20::make_nvp("interpolate", obj.get_interpolate()));
}
SAVE_INSTANTIATE(character_controller_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(character_controller_component, ser20::oarchive_binary_t);

LOAD(character_controller_component)
{
    float radius{0.5f};
    if(try_load(ar, ser20::make_nvp("radius", radius)))
    {
        obj.set_radius(radius);
    }
    float height{2.0f};
    if(try_load(ar, ser20::make_nvp("height", height)))
    {
        obj.set_height(height);
    }
    // Read over the live center: a load that lists one of its axes keeps the others.
    math::vec3 center = obj.get_center();
    if(try_load(ar, ser20::make_nvp("center", center)))
    {
        obj.set_center(center);
    }
    float step_height{0.3f};
    if(try_load(ar, ser20::make_nvp("step_height", step_height)))
    {
        obj.set_step_height(step_height);
    }
    float slope_limit{45.0f};
    if(try_load(ar, ser20::make_nvp("slope_limit", slope_limit)))
    {
        obj.set_slope_limit(slope_limit);
    }
    float skin_width{0.08f};
    if(try_load(ar, ser20::make_nvp("skin_width", skin_width)))
    {
        obj.set_skin_width(skin_width);
    }
    float gravity_scale{1.0f};
    if(try_load(ar, ser20::make_nvp("gravity_scale", gravity_scale)))
    {
        obj.set_gravity_scale(gravity_scale);
    }
    layer_mask include_layers;
    if(try_load(ar, ser20::make_nvp("include_layers", include_layers)))
    {
        obj.set_collision_include_mask(include_layers);
    }
    layer_mask exclude_layers;
    if(try_load(ar, ser20::make_nvp("exclude_layers", exclude_layers)))
    {
        obj.set_collision_exclude_mask(exclude_layers);
    }
    float terminal_velocity{55.0f};
    if(try_load(ar, ser20::make_nvp("terminal_velocity", terminal_velocity)) ||
       try_load(ar, ser20::make_nvp("fall_speed", terminal_velocity)))
    {
        obj.set_terminal_velocity(terminal_velocity);
    }
    float linear_damping{0.0f};
    if(try_load(ar, ser20::make_nvp("linear_damping", linear_damping)))
    {
        obj.set_linear_damping(linear_damping);
    }
    float push_strength{};
    if(try_load(ar, ser20::make_nvp("push_strength", push_strength)))
    {
        obj.set_push_strength(push_strength);
    }
    float knockback_friction{};
    if(try_load(ar, ser20::make_nvp("knockback_friction", knockback_friction)))
    {
        obj.set_knockback_friction(knockback_friction);
    }
    bool interpolate{true};
    if(try_load(ar, ser20::make_nvp("interpolate", interpolate)))
    {
        obj.set_interpolate(interpolate);
    }
}

LOAD_INSTANTIATE(character_controller_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(character_controller_component, ser20::iarchive_binary_t);

} // namespace unravel
