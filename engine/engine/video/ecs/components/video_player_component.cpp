#include "video_player_component.h"

#include <engine/audio/ecs/components/audio_source_component.h>
#include <engine/ecs/ecs_utils.h>
#include <logging/logging.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace unravel
{

namespace
{
auto to_audio_time(std::int64_t time_us) -> audio::duration_t
{
    return std::chrono::duration_cast<audio::duration_t>(std::chrono::microseconds(time_us));
}

auto to_video_time(audio::duration_t time) -> std::int64_t
{
    return std::chrono::round<std::chrono::microseconds>(time).count();
}

/// How fast game time runs against real time this frame: 0 on a frame that runs none, paused or play's first.
auto get_time_scale(const frame_times& times) -> float
{
    return times.unscaled.count() > 0 ? float(times.scaled.count() / times.unscaled.count()) : 0.0f;
}

/// Whether @p audio holds a sound it plays or holds paused.
auto has_audio_voice(const audio_source_component& audio) -> bool
{
    return audio.is_playing() || audio.is_paused();
}
} // namespace

void video_player_component::set_clip(const asset_handle<video_clip>& clip)
{
    if(clip == clip_)
    {
        return;
    }
    // A due Auto Play stays due: it reads the setting when it runs.
    const bool plays = runtime_.play_pending || is_playing();
    runtime_.play_pending = false;
    runtime_.stream.reset();
    runtime_.open_failed = false;
    runtime_.start_time.reset();
    clip_ = clip;
    if(plays)
    {
        play();
    }
}

auto video_player_component::get_clip() const -> const asset_handle<video_clip>&
{
    return clip_;
}

void video_player_component::set_target(const asset_handle<gfx::texture>& target)
{
    target_ = target;
}

auto video_player_component::get_target() const -> const asset_handle<gfx::texture>&
{
    return target_;
}

void video_player_component::set_autoplay(bool on)
{
    auto_play_ = on;
}

auto video_player_component::get_autoplay() const -> bool
{
    return auto_play_;
}

void video_player_component::set_loop(bool on)
{
    loop_ = on;
    if(runtime_.stream)
    {
        runtime_.stream->get_playback().set_loop(on);
        if(auto* audio = get_audio())
        {
            audio->set_loop(on);
        }
    }
}

auto video_player_component::is_looping() const -> bool
{
    return loop_;
}

void video_player_component::set_speed(float speed)
{
    speed_ = std::clamp(speed, 0.0f, max_speed);
    if(runtime_.stream)
    {
        runtime_.stream->get_playback().set_speed(speed_);
        if(auto* audio = get_audio())
        {
            audio->set_pitch(speed_);
        }
    }
}

auto video_player_component::get_speed() const -> float
{
    return speed_;
}

void video_player_component::set_audio_source(entt::handle entity)
{
    if(entity == audio_source_)
    {
        return;
    }
    // The sound the video started stops with the old entity; the new Audio Source takes the video up where it is.
    if(auto* audio = get_audio(); audio && runtime_.stream)
    {
        audio->stop();
    }
    audio_source_ = entity;
    if(is_playing())
    {
        play_audio();
    }
}

auto video_player_component::get_audio_source() const -> entt::handle
{
    return audio_source_;
}

void video_player_component::play()
{
    runtime_.play_pending = true;
    start_pending_play();
}

void video_player_component::pause()
{
    runtime_.play_pending = false;
    runtime_.auto_play_due = false;
    runtime_.start_time.reset();
    if(runtime_.stream)
    {
        runtime_.stream->get_playback().pause();
        if(auto* audio = get_audio(); audio && audio->is_playing())
        {
            audio->pause();
        }
    }
}

void video_player_component::stop()
{
    runtime_.play_pending = false;
    runtime_.auto_play_due = false;
    runtime_.start_time.reset();
    // Only a sound the video started: a player that never played leaves its Audio Source alone.
    const bool was_open = runtime_.stream != nullptr;
    runtime_.stream.reset();
    if(auto* audio = get_audio(); audio && was_open)
    {
        audio->stop();
    }
}

auto video_player_component::is_playing() const -> bool
{
    return runtime_.stream && runtime_.stream->get_playback().is_playing();
}

auto video_player_component::is_play_requested() const -> bool
{
    return runtime_.play_pending || (runtime_.auto_play_due && auto_play_) || is_playing();
}

auto video_player_component::get_time() const -> double
{
    if(!runtime_.stream)
    {
        return runtime_.start_time.value_or(0.0);
    }
    return double(runtime_.stream->get_playback().get_time_us()) / 1000000.0;
}

void video_player_component::set_time(double seconds)
{
    if(std::isnan(seconds))
    {
        return;
    }
    if(!runtime_.stream)
    {
        if(is_play_requested())
        {
            runtime_.start_time = seconds;
        }
        return;
    }
    // Clamped in seconds, so a huge value from a script stays in range of the microseconds it becomes.
    auto& playback = runtime_.stream->get_playback();
    const double length = double(playback.get_duration_us()) / 1000000.0;
    playback.seek(std::llround(std::clamp(seconds, 0.0, length) * 1000000.0));
    move_audio();
}

void video_player_component::on_play_begin()
{
    stop();
    runtime_.auto_play_due = true;
}

void video_player_component::update(const frame_times& times)
{
    take_auto_play();
    start_pending_play();
    // A start time waits only while the clip does: it opened there, failed to open or was never asked to play.
    if(!runtime_.play_pending)
    {
        runtime_.start_time.reset();
    }
    if(!runtime_.stream)
    {
        return;
    }
    // The sound sets the time, on its own clock, which no time scale slows.
    if(const auto* audio = get_audio(); audio && audio->is_playing() && is_playing())
    {
        runtime_.stream->follow(to_video_time(audio->get_playback_position()));
    }
    else
    {
        runtime_.stream->update(std::chrono::round<std::chrono::microseconds>(times.scaled).count(),
                                get_time_scale(times));
    }
    stop_closed_stream();
}

auto video_player_component::get_video_texture() const -> gfx::texture::ptr
{
    return runtime_.stream ? runtime_.stream->get_texture() : nullptr;
}

auto video_player_component::get_video_picture_version() const -> std::uint64_t
{
    return runtime_.stream ? runtime_.stream->get_picture_version() : 0;
}

auto video_player_component::open_stream() -> open_result
{
    if(runtime_.stream)
    {
        return open_result::opened;
    }
    if(!clip_.is_valid())
    {
        return open_result::failed;
    }
    const auto clip = clip_.try_get();
    if(!clip)
    {
        return open_result::waiting;
    }
    // The empty clip of a failed load: its load said why.
    if(asset_handle<video_clip>::is_empty(clip))
    {
        return open_result::failed;
    }
    auto stream = std::make_unique<video_stream>();
    if(!stream->open(clip))
    {
        if(!runtime_.open_failed)
        {
            APPLOG_WARNING("The video {} does not play. {}", clip_.id(), stream->get_error());
        }
        runtime_.open_failed = true;
        return open_result::failed;
    }
    stream->get_playback().set_loop(loop_);
    stream->get_playback().set_speed(speed_);
    runtime_.stream = std::move(stream);
    if(const auto start_time = runtime_.start_time)
    {
        runtime_.start_time.reset();
        set_time(*start_time);
    }
    return open_result::opened;
}

void video_player_component::stop_closed_stream()
{
    if(runtime_.stream->is_open())
    {
        return;
    }
    APPLOG_WARNING("The video {} stopped playing. {}", clip_.id(), runtime_.stream->get_error());
    stop();
}

void video_player_component::take_auto_play()
{
    if(!runtime_.auto_play_due)
    {
        return;
    }
    runtime_.auto_play_due = false;
    runtime_.play_pending = runtime_.play_pending || auto_play_;
}

void video_player_component::start_pending_play()
{
    if(!runtime_.play_pending)
    {
        return;
    }
    const open_result result = open_stream();
    if(result == open_result::waiting)
    {
        return;
    }
    runtime_.play_pending = false;
    if(result == open_result::opened)
    {
        runtime_.stream->get_playback().play();
        play_audio();
    }
}

auto video_player_component::get_audio() const -> audio_source_component*
{
    return audio_source_ ? audio_source_.try_get<audio_source_component>() : nullptr;
}

void video_player_component::play_audio()
{
    auto* audio = get_audio();
    if(!audio)
    {
        return;
    }
    audio->set_loop(loop_);
    audio->set_pitch(speed_);
    if(audio->is_paused())
    {
        audio->resume();
    }
    else if(!audio->is_playing() && !audio->play())
    {
        return;
    }
    audio->set_playback_position(to_audio_time(runtime_.stream->get_playback().get_time_us()));
}

void video_player_component::move_audio()
{
    if(is_playing())
    {
        play_audio();
        return;
    }
    if(auto* audio = get_audio(); audio && has_audio_voice(*audio))
    {
        audio->set_playback_position(to_audio_time(runtime_.stream->get_playback().get_time_us()));
    }
}

auto find_video_audio_problem(entt::handle entity) -> hpp::string_view
{
    if(is_deleted_entity(entity))
    {
        return "The Audio Source entity was deleted, so the video plays without sound: set another entity, or clear "
               "Audio Source.";
    }
    if(entity && !entity.all_of<audio_source_component>())
    {
        return "This entity has no Audio Source, so the video plays without sound: add an Audio Source to it, or set "
               "an entity that has one.";
    }
    return {};
}

} // namespace unravel
