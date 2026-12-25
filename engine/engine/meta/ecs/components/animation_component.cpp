#include "animation_component.hpp"
#include <engine/meta/animation/animation.hpp>
#include <engine/meta/animation/animation_controller.hpp>
#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{

REFLECT_INLINE(animation_retargeting_mode)
{
    entt::meta_factory<animation_retargeting_mode>{}
        .type("animation_retargeting_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "animation_retargeting_mode"},
            entt::attribute{"pretty_name", "Animation Retargeting Mode"},
        })
        .data<animation_retargeting_mode::index_based>("index_based"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "index_based"},
            entt::attribute{"pretty_name", "Index Based"},
        })
        .data<animation_retargeting_mode::name_based>("name_based"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "name_based"},
            entt::attribute{"pretty_name", "Name Based"},
        });
}

REFLECT_INLINE(animation_pose_retargeting)
{
    entt::meta_factory<animation_pose_retargeting>{}
        .type("animation_pose_retargeting"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "animation_pose_retargeting"},
            entt::attribute{"pretty_name", "Pose Retargeting"},
        })
        .data<animation_pose_retargeting::copy>("copy"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "copy"},
            entt::attribute{"pretty_name", "Copy"},
        })
        .data<animation_pose_retargeting::rest_aligned>("rest_aligned"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "rest_aligned"},
            entt::attribute{"pretty_name", "Rest Aligned"},
        });
}

REFLECT_INLINE(animation_retarget_pose)
{
    entt::meta_factory<animation_retarget_pose>{}
        .type("animation_retarget_pose"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "animation_retarget_pose"},
            entt::attribute{"pretty_name", "Retarget Pose"},
        })
        .data<animation_retarget_pose::bind_pose>("bind_pose"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bind_pose"},
            entt::attribute{"pretty_name", "Bind Pose"},
        })
        .data<animation_retarget_pose::t_pose>("t_pose"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "t_pose"},
            entt::attribute{"pretty_name", "T-Pose"},
        });
}

REFLECT(animation_component)
{
    entt::meta_factory<animation_component::culling_mode>{}
        .type("culling_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "culling_mode"},
            entt::attribute{"pretty_name", "Culling Mode"},
        })
        .data<animation_component::culling_mode::always_animate>("always_animate"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "always_animate"},
            entt::attribute{"pretty_name", "Always Animate"},
        })
        .data<animation_component::culling_mode::renderer_based>("renderer_based"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "renderer_based"},
            entt::attribute{"pretty_name", "Renderer Based"},
        });

    // The retarget pose only matters to Rest Aligned retargeting.
    const auto is_rest_aligned = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* animation = object.try_cast<animation_component>();
            return animation != nullptr && animation->get_pose_retargeting() == animation_pose_retargeting::rest_aligned;
        });

    // Overrides replace clips of a controller.
    const auto has_controller = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* animation = object.try_cast<animation_component>();
            return animation != nullptr && bool(animation->get_controller());
        });

    // Register animation_component class with entt
    entt::meta_factory<animation_component>{}
        .type("animation_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "animation_component"},
            entt::attribute{"category", "Animation"},
            entt::attribute{"pretty_name", "Animation"},
        })
        .func<&component_meta<animation_component>::exists>("component_exists"_hs)
        .func<&component_meta<animation_component>::add>("component_add"_hs)
        .func<&component_meta<animation_component>::save>("component_save"_hs)
        .func<&component_meta<animation_component>::load>("component_load"_hs)
        .func<&component_meta<animation_component>::remove>("component_remove"_hs)
        .data<&animation_component::set_animation, &animation_component::get_animation>("animation"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "animation"},
            entt::attribute{"pretty_name", "Animation"},
        })
        .data<&animation_component::set_controller, &animation_component::get_controller>("controller"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "controller"},
            entt::attribute{"pretty_name", "Controller"},
            entt::attribute{"tooltip", "State machine to play. While set, it drives the animation and the Animation clip is ignored."},
        })
        .data<&animation_component::set_clip_overrides, &animation_component::get_clip_overrides>("clip_overrides"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "clip_overrides"},
            entt::attribute{"pretty_name", "Clip Overrides"},
            entt::attribute{"element_label", "Clip"},
            entt::attribute{"tooltip",
                            "Clips this character plays in place of the controller's. Many characters can share one "
                            "controller and keep their own motions."},
            entt::attribute{"predicate", has_controller},
        })
        .data<&animation_component::set_autoplay, &animation_component::get_autoplay>("auto_play"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "auto_play"},
            entt::attribute{"pretty_name", "Auto Play"},
            entt::attribute{"tooltip", "Controls whether the animation should auto start."},
        })
        .data<&animation_component::set_culling_mode, &animation_component::get_culling_mode>("culling_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "culling_mode"},
            entt::attribute{"pretty_name", "Culling Mode"},
            entt::attribute{"tooltip", "Controls how the animation logic should be culled."},
        })
        .data<&animation_component::set_apply_root_motion, &animation_component::get_apply_root_motion>("apply_root_motion"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "apply_root_motion"},
            entt::attribute{"pretty_name", "Apply Root Motion"},
            entt::attribute{"tooltip",
                            "Moves and turns the entity by the root motion of the clips. A script that overrides "
                            "OnRootMotion is given the motion in its place."},
        })
        .data<&animation_component::set_speed, &animation_component::get_speed>("speed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "speed"},
            entt::attribute{"pretty_name", "Speed"},
            entt::attribute{"tooltip", "Controls the playback speed of the animation. 1.0 = normal speed, 2.0 = double speed, 0.5 = half speed."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 10.0f},
        })
        .data<&animation_component::set_retargeting_mode, &animation_component::get_retargeting_mode>("retargeting_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "retargeting_mode"},
            entt::attribute{"pretty_name", "Retargeting Mode"},
            entt::attribute{"tooltip", "Bone matching mode: index-based (fast, requires exact match) or name-based (flexible, works with different skeletons)"},
        })
        .data<&animation_component::set_pose_retargeting, &animation_component::get_pose_retargeting>("pose_retargeting"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pose_retargeting"},
            entt::attribute{"pretty_name", "Pose Retargeting"},
            entt::attribute{"tooltip", "Copy: clips play their local transforms as authored (clips exported with this model). Rest Aligned: clips from other exports (other root frame or unit scale) or skeletons of other proportions play correctly - each bone turns by what its source bone turned from the source's retarget pose, bone lengths stay this model's and motion scales with hip height."},
        })
        .data<&animation_component::set_retarget_pose, &animation_component::get_retarget_pose>("retarget_pose"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "retarget_pose"},
            entt::attribute{"pretty_name", "Retarget Pose"},
            entt::attribute{"tooltip", "The pose motion is measured from on the clip's skeleton and applied to on this one. Bind Pose: each skeleton's rest pose. Both must rest in the same pose. T-Pose: both skeletons straightened to a T-pose by humanoid role first (arms level, legs straight down), so a clip of an A-pose skeleton plays right on a T-pose one."},
            entt::attribute{"predicate", is_rest_aligned},
        })
        .data<&animation_component::set_retarget_pose_offsets, &animation_component::get_retarget_pose_offsets>("retarget_pose_offsets"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "retarget_pose_offsets"},
            entt::attribute{"pretty_name", "Retarget Pose Offsets"},
            entt::attribute{"element_label", "Offset"},
            entt::attribute{"tooltip", "Turns of this character's bones in its retarget pose, by humanoid role, in degrees about its side, up and forward axes (right-side roles mirrored). Every retargeted pose keeps them: raise both upper arms (0, 0, 20) to keep a stocky character's arms clear of its body."},
            entt::attribute{"predicate", is_rest_aligned},
        });
}

SAVE(animation_component)
{
    try_save(ar, ser20::make_nvp("animation", obj.get_animation()));
    try_save(ar, ser20::make_nvp("auto_play", obj.get_autoplay()));
    try_save(ar, ser20::make_nvp("culling_mode", obj.get_culling_mode()));
    try_save(ar, ser20::make_nvp("apply_root_motion", obj.get_apply_root_motion()));
    try_save(ar, ser20::make_nvp("speed", obj.get_speed()));
    try_save(ar, ser20::make_nvp("retargeting_mode", obj.get_retargeting_mode()));
    try_save(ar, ser20::make_nvp("pose_retargeting", obj.get_pose_retargeting()));
    try_save(ar, ser20::make_nvp("controller", obj.get_controller()));
    try_save(ar, ser20::make_nvp("retarget_pose", obj.get_retarget_pose()));
    try_save(ar, ser20::make_nvp("retarget_pose_offsets", obj.get_retarget_pose_offsets()));
    try_save(ar, ser20::make_nvp("clip_overrides", obj.get_clip_overrides()));
}
SAVE_INSTANTIATE(animation_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(animation_component, ser20::oarchive_binary_t);

LOAD(animation_component)
{
    asset_handle<animation_clip> animation;
    if(try_load(ar, ser20::make_nvp("animation", animation)))
    {
        obj.set_animation(animation);
    }

    bool auto_play{};
    if(try_load(ar, ser20::make_nvp("auto_play", auto_play)))
    {
        obj.set_autoplay(auto_play);
    }

    animation_component::culling_mode culling_mode{};
    if(try_load(ar, ser20::make_nvp("culling_mode", culling_mode)))
    {
        obj.set_culling_mode(culling_mode);
    }

    bool apply_root_motion{};
    if(try_load(ar, ser20::make_nvp("apply_root_motion", apply_root_motion)))
    {
        obj.set_apply_root_motion(apply_root_motion);
    }

    float speed{1.0f};
    if(try_load(ar, ser20::make_nvp("speed", speed)))
    {
        obj.set_speed(speed);
    }

    animation_retargeting_mode retargeting_mode{animation_retargeting_mode::name_based};
    if(try_load(ar, ser20::make_nvp("retargeting_mode", retargeting_mode)))
    {
        obj.set_retargeting_mode(retargeting_mode);
    }

    animation_pose_retargeting pose_retargeting{animation_pose_retargeting::copy};
    if(try_load(ar, ser20::make_nvp("pose_retargeting", pose_retargeting)))
    {
        obj.set_pose_retargeting(pose_retargeting);
    }

    asset_handle<animation_controller> controller;
    if(try_load(ar, ser20::make_nvp("controller", controller)))
    {
        obj.set_controller(controller);
    }

    animation_retarget_pose retarget_pose{animation_retarget_pose::bind_pose};
    if(try_load(ar, ser20::make_nvp("retarget_pose", retarget_pose)))
    {
        obj.set_retarget_pose(retarget_pose);
    }

    // Read over the live list: a load that lists some of its elements keeps the others as they are.
    auto retarget_pose_offsets = obj.get_retarget_pose_offsets();
    if(try_load(ar, ser20::make_nvp("retarget_pose_offsets", retarget_pose_offsets)))
    {
        obj.set_retarget_pose_offsets(retarget_pose_offsets);
    }

    auto clip_overrides = obj.get_clip_overrides();
    if(try_load(ar, ser20::make_nvp("clip_overrides", clip_overrides)))
    {
        obj.set_clip_overrides(clip_overrides);
    }
}
LOAD_INSTANTIATE(animation_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(animation_component, ser20::iarchive_binary_t);

} // namespace unravel
