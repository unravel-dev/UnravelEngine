#include "video_playback.h"

#include <algorithm>
#include <cmath>

namespace unravel
{

void video_playback::reset(hpp::span<const video_access_unit> units, std::int64_t duration_us)
{
    units_ = units;
    key_search_ = {};
    duration_us_ = std::max<std::int64_t>(duration_us, 0);
    time_us_ = 0;
    next_ = 0;
    restart_ = true;
    playing_ = false;
}

void video_playback::play()
{
    // A clip paused on its last picture plays again from the start.
    if(duration_us_ > 0 && time_us_ >= duration_us_)
    {
        restart_at(0);
    }
    playing_ = true;
}

void video_playback::pause()
{
    playing_ = false;
}

void video_playback::stop()
{
    playing_ = false;
    seek(0);
}

void video_playback::seek(std::int64_t time_us)
{
    const std::int64_t target = std::clamp<std::int64_t>(time_us, 0, duration_us_);
    const std::uint32_t key = find_key_at_or_before(target);
    // The decoder takes a later time without starting over while the units it already has lead there: its clock
    // only moves forward between restarts, and a key picture past them would leave units out.
    const bool continues = !restart_ && target >= time_us_ && key <= next_;
    if(continues)
    {
        time_us_ = target;
        return;
    }
    restart_at(target);
}

void video_playback::set_loop(bool loop)
{
    loop_ = loop;
}

void video_playback::set_speed(float speed)
{
    speed_ = std::max(speed, 0.0f);
}

auto video_playback::advance(std::int64_t elapsed_us) -> video_batch
{
    advance_clock(elapsed_us);
    return take_batch();
}

void video_playback::advance_clock(std::int64_t elapsed_us)
{
    if(!playing_ || duration_us_ <= 0)
    {
        return;
    }
    time_us_ += std::llround(double(std::max<std::int64_t>(elapsed_us, 0)) * double(speed_));
    if(time_us_ < duration_us_)
    {
        return;
    }
    if(loop_)
    {
        restart_at(time_us_ % duration_us_);
        return;
    }
    time_us_ = duration_us_;
    playing_ = false;
}

auto video_playback::take_batch() -> video_batch
{
    video_batch batch{.first = next_, .end = next_, .restart = restart_};
    // Units come in decode order, where a picture shown earlier can follow one shown later: the batch stops at the
    // first unit past the look-ahead, which the units after it may need.
    const std::int64_t limit = time_us_ + lookahead_us;
    while(next_ < units_.size() && units_[next_].pts_us <= limit)
    {
        ++next_;
    }
    batch.end = next_;
    batch.is_complete = next_ == units_.size();
    restart_ = false;
    return batch;
}

auto video_playback::get_time_us() const -> std::int64_t
{
    return time_us_;
}

auto video_playback::get_duration_us() const -> std::int64_t
{
    return duration_us_;
}

auto video_playback::is_playing() const -> bool
{
    return playing_;
}

auto video_playback::is_looping() const -> bool
{
    return loop_;
}

auto video_playback::get_speed() const -> float
{
    return speed_;
}

auto video_playback::find_key_at_or_before(std::int64_t time_us) -> std::uint32_t
{
    // Key pictures come in time order: the scan ends at the first unit shown after the time, past which every key
    // picture is later too. Every unit before the last search's end is at or before a later time, so a search for
    // one goes on from there.
    if(time_us < key_search_.time_us)
    {
        key_search_ = {};
    }
    std::uint32_t index = key_search_.end;
    std::uint32_t key = key_search_.key;
    for(; index < units_.size() && units_[index].pts_us <= time_us; ++index)
    {
        if(units_[index].is_key)
        {
            key = index;
        }
    }
    key_search_ = {time_us, index, key};
    return key;
}

void video_playback::restart_at(std::int64_t time_us)
{
    time_us_ = time_us;
    next_ = find_key_at_or_before(time_us);
    restart_ = true;
}

video_picture_watch::video_picture_watch(std::int64_t unit_us) : unit_us_(unit_us)
{
}

void video_picture_watch::note_update(std::int64_t time_us, std::uint32_t unit_count, std::int64_t now_us)
{
    const bool clock_moved = time_us_ != time_us;
    time_us_ = time_us;
    now_us_ = now_us;
    if(changing_updates_ > 0)
    {
        --changing_updates_;
    }
    if(clock_moved || unit_count > 0)
    {
        changing_updates_ = std::max(changing_updates_, unit_count + delay_updates);
        changing_until_us_ = std::max(changing_until_us_, now_us + std::int64_t(unit_count) * unit_us_ + delay_us);
    }
}

auto video_picture_watch::may_have_changed() const -> bool
{
    return changing_updates_ > 0 || now_us_ < changing_until_us_;
}

auto get_followed_video_time(std::int64_t video_us, std::int64_t audio_us) -> std::int64_t
{
    const std::int64_t sound_lag = video_us - audio_us;
    return sound_lag > 0 && sound_lag < video_follow_hold_us ? video_us : audio_us;
}

} // namespace unravel
