#include "audio_source_component.h"

#include <engine/audio/ecs/systems/audio_system.h>
#include <engine/engine.h>

namespace unravel
{

namespace
{
auto find_voice_pool() -> audio_voice_pool*
{
    auto& ctx = engine::context();
    if(!ctx.has<audio_system>())
    {
        return nullptr;
    }
    return &ctx.get_cached<audio_system>().get_voices();
}
} // namespace

audio_source_component::audio_source_component()
{
    params_.attenuation.curve = make_default_falloff_curve();
}

void audio_source_component::on_play_begin()
{
    voice_.reset();
    auto_play_consumed_ = false;
}
void audio_source_component::on_play_end()
{
    auto_play_consumed_ = true;
    voice_.reset();
}

void audio_source_component::start_autoplay()
{
    if(auto_play_ && !auto_play_consumed_)
    {
        auto_play_consumed_ = play();
    }
}

void audio_source_component::set_position(const math::vec3& position)
{
    params_.position = position;
    voice_.set_position(position);
}

void audio_source_component::set_loop(bool on)
{
    params_.loop = on;
    voice_.set_params(params_);
}

void audio_source_component::set_volume(float volume)
{
    fade_.is_active = false;
    params_.volume = clamp_audio_gain(volume);
    voice_.set_volume(params_.volume);
}

void audio_source_component::fade_to(float volume, float seconds, bool stop_at_end)
{
    fade_.start(params_.volume, clamp_audio_gain(volume), seconds, stop_at_end);
}

void audio_source_component::update_fade(float seconds)
{
    if(!fade_.is_active)
    {
        return;
    }
    params_.volume = clamp_audio_gain(fade_.advance(seconds));
    voice_.set_volume(params_.volume);
    if(!fade_.is_active && fade_.stop_at_end)
    {
        stop();
    }
}

void audio_source_component::set_pitch(float pitch)
{
    params_.pitch = clamp_audio_pitch(pitch);
    voice_.set_params(params_);
}

void audio_source_component::set_falloff(audio_falloff falloff)
{
    params_.attenuation.falloff = falloff;
    voice_.set_params(params_);
}

auto audio_source_component::get_falloff() const -> audio_falloff
{
    return params_.attenuation.falloff;
}

void audio_source_component::set_falloff_curve(const math::gradient<float>& curve)
{
    params_.attenuation.curve = curve;
    voice_.set_params(params_);
}

auto audio_source_component::get_falloff_curve() const -> const math::gradient<float>&
{
    return params_.attenuation.curve;
}

void audio_source_component::set_volume_rolloff(float rolloff)
{
    params_.attenuation.rolloff = clamp_audio_rolloff(rolloff);
    voice_.set_params(params_);
}

void audio_source_component::set_range(const frange_t& range)
{
    params_.attenuation.range = clamp_audio_range(range);
    voice_.set_params(params_);
}

void audio_source_component::set_autoplay(bool on)
{
    auto_play_ = on;
}

auto audio_source_component::get_autoplay() const -> bool
{
    return auto_play_;
}

auto audio_source_component::get_volume() const -> float
{
    return params_.volume;
}

auto audio_source_component::get_pitch() const -> float
{
    return params_.pitch;
}

auto audio_source_component::get_volume_rolloff() const -> float
{
    return params_.attenuation.rolloff;
}

auto audio_source_component::get_range() const -> const frange_t&
{
    return params_.attenuation.range;
}

void audio_source_component::set_playback_position(audio::duration_t offset)
{
    voice_.set_playback_position(offset);
}

auto audio_source_component::get_playback_position() const -> audio::duration_t
{
    return voice_.get_playback_position();
}

auto audio_source_component::get_playback_duration() const -> audio::duration_t
{
    return voice_.get_playback_duration();
}

auto audio_source_component::play() -> bool
{
    if(!sound_)
    {
        return false;
    }
    // get() hands back the shared empty clip for a failed load, which the pool refuses.
    auto clip = sound_.get();
    auto pool = find_voice_pool();
    if(!pool)
    {
        return false;
    }
    voice_ = pool->acquire(clip, params_);
    return voice_.is_alive();
}

void audio_source_component::stop()
{
    voice_.reset();
}

void audio_source_component::pause()
{
    voice_.pause();
}

void audio_source_component::resume()
{
    voice_.resume();
}

void audio_source_component::set_mute(bool mute)
{
    params_.mute = mute;
    voice_.set_params(params_);
}

auto audio_source_component::is_muted() const -> bool
{
    return params_.mute;
}

auto audio_source_component::is_playing() const -> bool
{
    return voice_.is_playing();
}

auto audio_source_component::is_paused() const -> bool
{
    return voice_.is_paused();
}

auto audio_source_component::is_looping() const -> bool
{
    return params_.loop;
}

void audio_source_component::set_spatial(bool spatial)
{
    params_.spatial = spatial;
    voice_.set_params(params_);
}

auto audio_source_component::is_spatial() const -> bool
{
    return params_.spatial;
}

void audio_source_component::set_bus(audio_bus bus)
{
    params_.bus = bus;
    voice_.set_params(params_);
}

auto audio_source_component::get_bus() const -> audio_bus
{
    return params_.bus;
}

void audio_source_component::set_priority(int priority)
{
    params_.priority = priority;
    voice_.set_params(params_);
}

auto audio_source_component::get_priority() const -> int
{
    return params_.priority;
}

auto audio_source_component::has_source() const -> bool
{
    return voice_.get_source() != nullptr;
}

void audio_source_component::set_clip(const asset_handle<audio_clip>& clip)
{
    const bool was_playing = is_playing();
    const bool was_paused = is_paused();

    stop();

    sound_ = clip;

    if(was_playing)
    {
        play();
    }
    else if(was_paused)
    {
        if(play())
        {
            pause();
        }
    }
}

auto audio_source_component::get_clip() const -> const asset_handle<audio_clip>&
{
    return sound_;
}

} // namespace unravel
