#include "audio_source_component.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/audio/audio_clip.hpp>
#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/core/math/vector.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

namespace unravel
{
REFLECT(audio_bus)
{
    entt::meta_factory<audio_bus>{}
        .type("audio_bus"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "audio_bus"},
            entt::attribute{"pretty_name", "Audio Bus"},
        })
        .data<audio_bus::sfx>("sfx"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sfx"},
            entt::attribute{"pretty_name", "SFX"},
        })
        .data<audio_bus::music>("music"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "music"},
            entt::attribute{"pretty_name", "Music"},
        })
        .data<audio_bus::ui>("ui"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ui"},
            entt::attribute{"pretty_name", "UI"},
        });
}

REFLECT(audio_falloff)
{
    entt::meta_factory<audio_falloff>{}
        .type("audio_falloff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "audio_falloff"},
            entt::attribute{"pretty_name", "Audio Falloff"},
        })
        .data<audio_falloff::linear>("linear"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "linear"},
            entt::attribute{"pretty_name", "Linear"},
        })
        .data<audio_falloff::logarithmic>("logarithmic"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "logarithmic"},
            entt::attribute{"pretty_name", "Logarithmic"},
        })
        .data<audio_falloff::custom>("custom"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "custom"},
            entt::attribute{"pretty_name", "Custom"},
        });
}

REFLECT(audio_source_component)
{
    // Inspector visibility: a setting shows only where it applies.
    const auto when = [](auto test)
    {
        return entt::property_predicate<bool>(
            [test](const entt::meta_any& object)
            {
                const auto* source = object.try_cast<audio_source_component>();
                return source != nullptr && test(*source);
            });
    };
    const auto is_spatial = when([](const audio_source_component& source) { return source.is_spatial(); });
    const auto has_rolloff =
        when([](const audio_source_component& source)
             { return source.is_spatial() && source.get_falloff() != audio_falloff::custom; });
    const auto has_falloff_curve =
        when([](const audio_source_component& source)
             { return source.is_spatial() && source.get_falloff() == audio_falloff::custom; });

    entt::meta_factory<audio_source_component>{}
        .type("audio_source_component"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "audio_source_component"},
            entt::attribute{"category", "Audio"},
            entt::attribute{"pretty_name", "Audio Source"},
        })
        .func<&component_meta<audio_source_component>::exists>("component_exists"_hs)
        .func<&component_meta<audio_source_component>::add>("component_add"_hs)
        .func<&component_meta<audio_source_component>::remove>("component_remove"_hs)
        .func<&component_meta<audio_source_component>::save>("component_save"_hs)
        .func<&component_meta<audio_source_component>::load>("component_load"_hs)
        .data<&audio_source_component::set_autoplay, &audio_source_component::get_autoplay>("auto_play"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "auto_play"},
            entt::attribute{"pretty_name", "Auto Play"},
        })
        .data<&audio_source_component::set_loop, &audio_source_component::is_looping>("loop"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "loop"},
            entt::attribute{"pretty_name", "Loop"},
        })
        .data<&audio_source_component::set_mute, &audio_source_component::is_muted>("mute"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mute"},
            entt::attribute{"pretty_name", "Mute"},
        })
        .data<&audio_source_component::set_spatial, &audio_source_component::is_spatial>("spatial"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "spatial"},
            entt::attribute{"pretty_name", "Spatial (3D)"},
            entt::attribute{"tooltip", "On places the sound in the world, and it gets quieter with the distance to "
                                       "the listener. Off plays it in 2D, as for UI and music. A clip in stereo plays "
                                       "as it is either way."},
        })
        .data<&audio_source_component::set_bus, &audio_source_component::get_bus>("bus"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bus"},
            entt::attribute{"pretty_name", "Bus"},
        })
        .data<&audio_source_component::set_priority, &audio_source_component::get_priority>("priority"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "priority"},
            entt::attribute{"pretty_name", "Priority"},
            entt::attribute{"tooltip", "Which sounds are heard when more play than the project's Audio > Max Voices "
                                       "allows. Higher priorities are kept, then the louder sounds. A source that is "
                                       "not heard plays on and comes back when there is room."},
        })
        .data<&audio_source_component::set_volume, &audio_source_component::get_volume>("volume"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "volume"},
            entt::attribute{"pretty_name", "Volume"},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
        })
        .data<&audio_source_component::set_pitch, &audio_source_component::get_pitch>("pitch"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pitch"},
            entt::attribute{"pretty_name", "Pitch"},
            entt::attribute{"tooltip", "A multiplier for the frequency (sample rate) of the source's buffer."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", audio_max_pitch},
        })
        .data<&audio_source_component::set_falloff, &audio_source_component::get_falloff>("falloff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "falloff"},
            entt::attribute{"pretty_name", "Falloff"},
            entt::attribute{"predicate", is_spatial},
            entt::attribute{"tooltip", "How the sound gets quieter between the two ends of Range. Linear loses the "
                                       "same share with every metre. Logarithmic halves with every doubling of the "
                                       "distance, as sound does in the open, and fades out before the far end. "
                                       "Custom follows a curve."},
        })
        .data<&audio_source_component::set_falloff_curve, &audio_source_component::get_falloff_curve>("falloff_curve"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "falloff_curve"},
            entt::attribute{"pretty_name", "Falloff Curve"},
            entt::attribute{"predicate", has_falloff_curve},
            entt::attribute{"tooltip", "The volume over Range: the left end is the near distance, the right end the "
                                       "far one. Its last value holds farther away, so a curve that ends above 0 is "
                                       "heard everywhere."},
        })
        .data<&audio_source_component::set_volume_rolloff, &audio_source_component::get_volume_rolloff>("volume_rolloff"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "volume_rolloff"},
            entt::attribute{"pretty_name", "Volume Rolloff"},
            entt::attribute{"predicate", has_rolloff},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", audio_max_rolloff},
            entt::attribute{"tooltip", "How strongly the sound gets quieter with the distance. With a Linear falloff, "
                                       "0 keeps the volume and 1 reaches silence at the far end of Range. A "
                                       "Logarithmic one always ends in silence there."},
        })
        .data<&audio_source_component::set_range, &audio_source_component::get_range>("range"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "range"},
            entt::attribute{"pretty_name", "Range"},
            entt::attribute{"predicate", is_spatial},
            entt::attribute{"tooltip", "The distances to the listener, in metres, that the sound gets quieter "
                                       "between. It has its full volume up to the first."},
        })
        .data<&audio_source_component::set_clip, &audio_source_component::get_clip>("clip"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "clip"},
            entt::attribute{"pretty_name", "Clip"},
        })
        .data<nullptr, &audio_source_component::is_playing>("is_playing"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "is_playing"},
            entt::attribute{"pretty_name", "Is Playing"},
            entt::attribute{"tooltip", "Whether the source is playing its clip (play mode)."},
        });
}

SAVE(audio_source_component)
{
    try_save(ar, ser20::make_nvp("auto_play", obj.get_autoplay()));
    try_save(ar, ser20::make_nvp("loop", obj.is_looping()));
    try_save(ar, ser20::make_nvp("mute", obj.is_muted()));
    try_save(ar, ser20::make_nvp("spatial", obj.is_spatial()));
    try_save(ar, ser20::make_nvp("bus", obj.get_bus()));
    try_save(ar, ser20::make_nvp("priority", obj.get_priority()));
    try_save(ar, ser20::make_nvp("volume", obj.get_volume()));
    try_save(ar, ser20::make_nvp("pitch", obj.get_pitch()));
    try_save(ar, ser20::make_nvp("falloff", obj.get_falloff()));
    try_save(ar, ser20::make_nvp("falloff_curve", obj.get_falloff_curve()));
    try_save(ar, ser20::make_nvp("volume_rolloff", obj.get_volume_rolloff()));
    try_save(ar, ser20::make_nvp("range", obj.get_range()));
    try_save(ar, ser20::make_nvp("clip", obj.get_clip()));
}
SAVE_INSTANTIATE(audio_source_component, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(audio_source_component, ser20::oarchive_binary_t);

LOAD(audio_source_component)
{
    bool auto_play{};
    if(try_load(ar, ser20::make_nvp("auto_play", auto_play)))
    {
        obj.set_autoplay(auto_play);
    }

    bool loop{};
    if(try_load(ar, ser20::make_nvp("loop", loop)))
    {
        obj.set_loop(loop);
    }

    bool mute{};
    if(try_load(ar, ser20::make_nvp("mute", mute)))
    {
        obj.set_mute(mute);
    }

    bool spatial{false};
    if(try_load(ar, ser20::make_nvp("spatial", spatial)))
    {
        obj.set_spatial(spatial);
    }

    audio_bus bus{audio_bus::sfx};
    if(try_load(ar, ser20::make_nvp("bus", bus)))
    {
        obj.set_bus(bus);
    }

    int priority{0};
    if(try_load(ar, ser20::make_nvp("priority", priority)))
    {
        obj.set_priority(priority);
    }

    float volume{1.0f};
    if(try_load(ar, ser20::make_nvp("volume", volume)))
    {
        obj.set_volume(volume);
    }

    float pitch{1.0f};
    if(try_load(ar, ser20::make_nvp("pitch", pitch)))
    {
        obj.set_pitch(pitch);
    }

    audio_falloff falloff{audio_falloff::linear};
    if(try_load(ar, ser20::make_nvp("falloff", falloff)))
    {
        obj.set_falloff(falloff);
    }

    auto falloff_curve = obj.get_falloff_curve();
    if(try_load(ar, ser20::make_nvp("falloff_curve", falloff_curve)))
    {
        obj.set_falloff_curve(falloff_curve);
    }

    float volume_rolloff{1.0f};
    if(try_load(ar, ser20::make_nvp("volume_rolloff", volume_rolloff)))
    {
        obj.set_volume_rolloff(volume_rolloff);
    }

    // Read over the live range: a load that lists one of its ends keeps the other.
    frange_t range = obj.get_range();
    if(try_load(ar, ser20::make_nvp("range", range)))
    {
        obj.set_range(range);
    }

    asset_handle<audio_clip> clip;
    if(try_load(ar, ser20::make_nvp("clip", clip)))
    {
        obj.set_clip(clip);
    }
}
LOAD_INSTANTIATE(audio_source_component, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(audio_source_component, ser20::iarchive_binary_t);
} // namespace unravel
