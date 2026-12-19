#include "video_player_component.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/ecs/entity_reference.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{
REFLECT(video_player_component)
{
    entt::meta_factory<video_player_component>{}
        .type("video_player_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "video_player_component"},
            entt::attribute{"category", "Video"},
            entt::attribute{"pretty_name", "Video Player"},
        })
        .func<&component_meta<video_player_component>::exists>("component_exists"_hs)
        .func<&component_meta<video_player_component>::add>("component_add"_hs)
        .func<&component_meta<video_player_component>::remove>("component_remove"_hs)
        .func<&component_meta<video_player_component>::save>("component_save"_hs)
        .func<&component_meta<video_player_component>::load>("component_load"_hs)
        .data<&video_player_component::set_clip, &video_player_component::get_clip>("clip"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "clip"},
            entt::attribute{"pretty_name", "Clip"},
            entt::attribute{"tooltip",
                            "The Video Clip it plays. A clip holds no sound: set Audio Source to play its sound with "
                            "it."},
        })
        .data<&video_player_component::set_target, &video_player_component::get_target>("target"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "target"},
            entt::attribute{"pretty_name", "Target"},
            entt::attribute{"tooltip",
                            "The Render Texture the pictures are copied into, stretched to the texture's size. A "
                            "material, a UI image or a script then shows the video: a screen, a billboard, a menu "
                            "background."},
        })
        .data<&video_player_component::set_autoplay, &video_player_component::get_autoplay>("auto_play"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "auto_play"},
            entt::attribute{"pretty_name", "Auto Play"},
            entt::attribute{"tooltip", "Plays the clip when play starts, and when the entity becomes active in play."},
        })
        .data<&video_player_component::set_loop, &video_player_component::is_looping>("loop"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "loop"},
            entt::attribute{"pretty_name", "Loop"},
            entt::attribute{"tooltip", "Starts the clip over at its end. Off, it stops on its last picture."},
        })
        .data<&video_player_component::set_speed, &video_player_component::get_speed>("speed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "speed"},
            entt::attribute{"pretty_name", "Speed"},
            entt::attribute{"tooltip",
                            "How fast the clip plays: 1 is its own speed, 0.5 half speed. It follows game time, so "
                            "it pauses with the game and slows with its time scale. While its Audio Source plays, it "
                            "follows the sound, which plays at this speed and no time scale slows."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", video_player_component::max_speed},
            entt::attribute{"step", 0.05f},
        })
        .data<&video_player_component::set_audio_source, &video_player_component::get_audio_source>("audio_source"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "audio_source"},
            entt::attribute{"pretty_name", "Audio Source"},
            entt::attribute{"tooltip",
                            "The entity whose Audio Source plays the video's sound. The player starts, pauses, stops, "
                            "moves and loops the sound with the video and plays it at the video's Speed, and while "
                            "the sound plays the video keeps to it. Empty, the video plays without sound."},
        })
        .data<nullptr, &video_player_component::is_playing>("is_playing"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "is_playing"},
            entt::attribute{"pretty_name", "Is Playing"},
            entt::attribute{"tooltip", "Whether the clip's clock runs. It runs only in play."},
        });
}

SAVE(video_player_component)
{
    try_save(ar, ser20::make_nvp("clip", obj.get_clip()));
    try_save(ar, ser20::make_nvp("target", obj.get_target()));
    try_save(ar, ser20::make_nvp("auto_play", obj.get_autoplay()));
    try_save(ar, ser20::make_nvp("loop", obj.is_looping()));
    try_save(ar, ser20::make_nvp("speed", obj.get_speed()));
    save_entity_reference(ar, "audio_source", obj.get_audio_source());
}
SAVE_INSTANTIATE(video_player_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(video_player_component, ser20::oarchive_binary_t);

LOAD(video_player_component)
{
    asset_handle<video_clip> clip = obj.get_clip();
    if(try_load(ar, ser20::make_nvp("clip", clip)))
    {
        obj.set_clip(clip);
    }

    asset_handle<gfx::texture> target = obj.get_target();
    if(try_load(ar, ser20::make_nvp("target", target)))
    {
        obj.set_target(target);
    }

    bool auto_play = obj.get_autoplay();
    if(try_load(ar, ser20::make_nvp("auto_play", auto_play)))
    {
        obj.set_autoplay(auto_play);
    }

    bool loop = obj.is_looping();
    if(try_load(ar, ser20::make_nvp("loop", loop)))
    {
        obj.set_loop(loop);
    }

    float speed = obj.get_speed();
    if(try_load(ar, ser20::make_nvp("speed", speed)))
    {
        obj.set_speed(speed);
    }

    entt::handle audio_source = obj.get_audio_source();
    load_entity_reference(ar, "audio_source", audio_source);
    obj.set_audio_source(audio_source);
}
LOAD_INSTANTIATE(video_player_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(video_player_component, ser20::iarchive_binary_t);
} // namespace unravel
