#include "audio_voice_pool.h"

#include <audiopp/exception.h>
#include <audiopp/source.h>
#include <logging/logging.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace unravel
{

namespace
{

constexpr uint32_t generation_shift = 32;
constexpr uint64_t slot_mask = 0xffffffffull;
/// Gain nobody hears: -60 dB.
constexpr float silent_gain = 1e-3f;
/// A loop holds its place against sounds up to this much louder: they end soon, and music is often the quieter one.
constexpr float loop_weight = 4.0f;
/// A voice that waits has to be clearly louder, or two that are about as loud would keep replacing each other.
constexpr float waiting_weight = 0.5f;

void make_usable(audio_voice_params& params, bool is_one_shot)
{
    params.volume = clamp_audio_gain(params.volume);
    params.pitch = clamp_audio_pitch(params.pitch);
    params.attenuation.rolloff = clamp_audio_rolloff(params.attenuation.rolloff);
    params.attenuation.range = clamp_audio_range(params.attenuation.range);
    params.loop = params.loop && !is_one_shot;
}

} // namespace

auto clamp_audio_gain(float gain) -> float
{
    // fmax drops a NaN operand, so NaN lands on 0.
    return std::fmin(1.0f, std::fmax(0.0f, gain));
}

auto clamp_audio_pitch(float pitch) -> float
{
    return std::clamp(pitch, 0.0f, audio_max_pitch);
}

auto is_freed_before(const audio_voice_rank& lhs, const audio_voice_rank& rhs) -> bool
{
    const auto make_key = [](const audio_voice_rank& rank)
    {
        return std::make_tuple(rank.is_audible, rank.priority, rank.loudness, !rank.is_one_shot, rank.serial);
    };
    return make_key(lhs) < make_key(rhs);
}

audio_voice_handle::audio_voice_handle(std::weak_ptr<audio_voice_pool*> pool, uint64_t id)
    : pool_(std::move(pool))
    , id_(id)
{
}

audio_voice_handle::~audio_voice_handle()
{
    reset();
}

audio_voice_handle::audio_voice_handle(const audio_voice_handle& /*rhs*/) noexcept
{
}

auto audio_voice_handle::operator=(const audio_voice_handle& rhs) -> audio_voice_handle&
{
    if(this != &rhs)
    {
        reset();
    }
    return *this;
}

audio_voice_handle::audio_voice_handle(audio_voice_handle&& rhs) noexcept
    : pool_(std::move(rhs.pool_))
    , id_(std::exchange(rhs.id_, 0))
{
}

auto audio_voice_handle::operator=(audio_voice_handle&& rhs) noexcept -> audio_voice_handle&
{
    if(this != &rhs)
    {
        reset();
        pool_ = std::move(rhs.pool_);
        id_ = std::exchange(rhs.id_, 0);
    }
    return *this;
}

auto audio_voice_handle::get_pool() const -> audio_voice_pool*
{
    if(id_ == 0)
    {
        return nullptr;
    }
    const auto pool = pool_.lock();
    return pool ? *pool : nullptr;
}

auto audio_voice_handle::is_alive() const -> bool
{
    const auto pool = get_pool();
    return pool && pool->is_alive(id_);
}

auto audio_voice_handle::is_playing() const -> bool
{
    const auto pool = get_pool();
    return pool && pool->is_playing(id_);
}

auto audio_voice_handle::is_paused() const -> bool
{
    const auto pool = get_pool();
    return pool && pool->is_paused(id_);
}

void audio_voice_handle::pause()
{
    if(auto pool = get_pool())
    {
        pool->pause(id_);
    }
}

void audio_voice_handle::resume()
{
    if(auto pool = get_pool())
    {
        pool->resume(id_);
    }
}

void audio_voice_handle::set_params(const audio_voice_params& params)
{
    if(auto pool = get_pool())
    {
        pool->set_params(id_, params);
    }
}

void audio_voice_handle::set_volume(float volume)
{
    if(auto pool = get_pool())
    {
        pool->set_volume(id_, volume);
    }
}

void audio_voice_handle::set_position(const math::vec3& position)
{
    if(auto pool = get_pool())
    {
        pool->set_position(id_, position);
    }
}

void audio_voice_handle::set_playback_position(audio::duration_t position)
{
    if(auto pool = get_pool())
    {
        pool->set_playback_position(id_, position);
    }
}

auto audio_voice_handle::get_source() const -> audio::source*
{
    const auto pool = get_pool();
    return pool ? pool->get_source(id_) : nullptr;
}

auto audio_voice_handle::get_playback_position() const -> audio::duration_t
{
    const auto pool = get_pool();
    return pool ? pool->get_playback_position(id_) : audio::duration_t{};
}

auto audio_voice_handle::get_playback_duration() const -> audio::duration_t
{
    const auto pool = get_pool();
    return pool ? pool->get_playback_duration(id_) : audio::duration_t{};
}

void audio_voice_handle::reset()
{
    if(auto pool = get_pool())
    {
        pool->stop(id_);
    }
    pool_.reset();
    id_ = 0;
}

auto audio_voice_pool::voice::is_alive() const -> bool
{
    return clip != nullptr;
}

auto audio_voice_pool::voice::is_halted() const -> bool
{
    return is_paused || is_held;
}

audio_voice_pool::audio_voice_pool(int max_voices)
    : max_voices_(std::max(max_voices, 1))
    , self_(std::make_shared<audio_voice_pool*>(this))
{
}

audio_voice_pool::~audio_voice_pool()
{
    // Expire the handles first: an owner destroyed later must not reach a dead pool.
    self_.reset();
    stop_all();
}

auto audio_voice_pool::make_id(uint32_t index) const -> uint64_t
{
    // The slot is stored 1-based so that 0 never names a voice.
    return (uint64_t(voices_[index].generation) << generation_shift) | uint64_t(index + 1u);
}

auto audio_voice_pool::find_voice(uint64_t id) -> voice*
{
    const auto slot = uint64_t(id & slot_mask);
    if(slot == 0 || slot > voices_.size())
    {
        return nullptr;
    }
    auto& v = voices_[slot - 1];
    if(!v.is_alive() || v.generation != uint32_t(id >> generation_shift))
    {
        return nullptr;
    }
    return &v;
}

auto audio_voice_pool::find_voice(uint64_t id) const -> const voice*
{
    return const_cast<audio_voice_pool*>(this)->find_voice(id);
}

auto audio_voice_pool::is_start_allowed(const hpp::uuid& clip_uid, time_point now) const -> bool
{
    auto it = limits_.find(clip_uid);
    if(it == limits_.end())
    {
        return true;
    }
    const auto& limit = it->second;
    return !limit.has_started || now - limit.last_start >= limit.min_interval;
}

void audio_voice_pool::mark_started(const hpp::uuid& clip_uid, time_point now)
{
    auto it = limits_.find(clip_uid);
    if(it != limits_.end())
    {
        it->second.last_start = now;
        it->second.has_started = true;
    }
}

void audio_voice_pool::free_clip_overflow(const hpp::uuid& clip_uid)
{
    auto it = limits_.find(clip_uid);
    if(it == limits_.end())
    {
        return;
    }
    const int max_voices = it->second.max_voices;
    while(max_voices > 0)
    {
        int count = 0;
        uint32_t oldest = 0;
        uint64_t oldest_serial = std::numeric_limits<uint64_t>::max();
        for(uint32_t i = 0; i < uint32_t(voices_.size()); ++i)
        {
            const auto& v = voices_[i];
            if(!v.is_alive() || !v.is_one_shot || v.clip_uid != clip_uid)
            {
                continue;
            }
            ++count;
            if(v.serial < oldest_serial)
            {
                oldest_serial = v.serial;
                oldest = i;
            }
        }
        if(count < max_voices)
        {
            return;
        }
        release(oldest);
    }
}

auto audio_voice_pool::get_rank(const voice& v) -> audio_voice_rank
{
    audio_voice_rank rank;
    rank.is_audible = v.gain > silent_gain && !v.is_paused;
    rank.priority = v.params.priority;
    rank.loudness = v.gain * (v.params.loop ? loop_weight : 1.0f) * (v.is_waiting ? waiting_weight : 1.0f);
    rank.is_one_shot = v.is_one_shot;
    rank.serial = v.serial;
    return rank;
}

/// Whether a voice plays on a source if there is room for it. One that has a source keeps it. An owner's voice that
/// would not be heard needs none.
auto audio_voice_pool::is_candidate(const voice& v) -> bool
{
    if(!v.is_alive())
    {
        return false;
    }
    return v.source || (!v.is_halted() && (v.is_one_shot || v.gain > silent_gain));
}

/// Collects the voices that would play on a source, the ones that get one first.
/// @return How many get one.
auto audio_voice_pool::rank_candidates() -> std::size_t
{
    candidates_.clear();
    for(uint32_t i = 0; i < uint32_t(voices_.size()); ++i)
    {
        if(is_candidate(voices_[i]))
        {
            candidates_.push_back({get_rank(voices_[i]), i});
        }
    }
    const auto places = std::size_t(max_voices_);
    if(candidates_.size() <= places)
    {
        return candidates_.size();
    }
    std::nth_element(candidates_.begin(),
                     candidates_.begin() + std::ptrdiff_t(places),
                     candidates_.end(),
                     [](const candidate& lhs, const candidate& rhs)
                     {
                         return is_freed_before(rhs.rank, lhs.rank);
                     });
    return places;
}

/// Hands the sources to the voices that matter most.
void audio_voice_pool::give_sources()
{
    const auto heard = rank_candidates();
    for(std::size_t i = heard; i < candidates_.size(); ++i)
    {
        take_source(candidates_[i].index);
    }
    for(std::size_t i = 0; i < heard; ++i)
    {
        auto& v = voices_[candidates_[i].index];
        if(!v.source && !start(v))
        {
            // The device has no more sources.
            break;
        }
    }
    settle_voices_without_source();
}

/// An owner's voice without a source waits, a one-shot ends. A paused one is as it was once it goes on.
void audio_voice_pool::settle_voices_without_source()
{
    for(uint32_t i = 0; i < uint32_t(voices_.size()); ++i)
    {
        auto& v = voices_[i];
        if(!v.is_alive() || v.source || v.is_halted())
        {
            continue;
        }
        if(v.is_one_shot)
        {
            release(i);
            continue;
        }
        v.is_waiting = true;
    }
}

auto audio_voice_pool::create_source() -> std::unique_ptr<audio::source>
{
    try
    {
        auto source = std::make_unique<audio::source>();
        has_source_problem_ = false;
        return source;
    }
    catch(const audio::exception& e)
    {
        if(!std::exchange(has_source_problem_, true))
        {
            APPLOG_ERROR(e.what());
        }
        return nullptr;
    }
}

/// Takes the source away from a voice that has one. A one-shot ends without it; an owner's voice counts on from here.
void audio_voice_pool::take_source(uint32_t index)
{
    auto& v = voices_[index];
    if(!v.source)
    {
        return;
    }
    if(v.is_one_shot)
    {
        release(index);
        return;
    }
    v.waiting_at = v.source->get_playback_position();
    v.source->force_stop();
    v.source.reset();
}

/// Plays a voice on a source of its own from where it is.
/// @return False when there is no source.
auto audio_voice_pool::start(voice& v) -> bool
{
    v.source = create_source();
    if(!v.source)
    {
        return false;
    }
    v.is_waiting = false;
    // The voice's gain holds its distance already.
    v.source->set_volume_rolloff(0.0f);
    apply_to_source(v);
    const bool is_under_way = v.waiting_at.count() > 0.0;
    if(is_under_way)
    {
        // A sound taken up in its middle would click at its full gain, which it gets at the next update.
        v.source->set_volume(0.0f);
    }
    v.source->bind(*v.clip);
    if(is_under_way)
    {
        v.source->set_playback_position(v.waiting_at);
    }
    v.source->play();
    return true;
}

auto audio_voice_pool::add_voice(const std::shared_ptr<audio_clip>& clip,
                                 const audio_voice_params& params,
                                 bool is_one_shot) -> uint32_t
{
    uint32_t index = 0;
    if(!free_slots_.empty())
    {
        index = free_slots_.back();
        free_slots_.pop_back();
    }
    else
    {
        index = uint32_t(voices_.size());
        voices_.emplace_back();
    }
    auto& v = voices_[index];
    v.clip = clip;
    v.params = params;
    make_usable(v.params, is_one_shot);
    v.serial = next_serial_++;
    v.is_one_shot = is_one_shot;
    return index;
}

auto audio_voice_pool::play(const std::shared_ptr<audio_clip>& clip,
                            const hpp::uuid& clip_uid,
                            const audio_voice_params& params) -> uint64_t
{
    const auto now = std::chrono::steady_clock::now();
    if(!clip || !clip->is_valid() || !is_start_allowed(clip_uid, now))
    {
        return 0;
    }
    // A clip at its own limit makes room by stopping its oldest voice.
    free_clip_overflow(clip_uid);
    const auto index = add_voice(clip, params, true);
    voices_[index].clip_uid = clip_uid;
    mark_started(clip_uid, now);
    return make_id(index);
}

auto audio_voice_pool::acquire(const std::shared_ptr<audio_clip>& clip, const audio_voice_params& params)
    -> audio_voice_handle
{
    if(!clip || !clip->is_valid())
    {
        return {};
    }
    return audio_voice_handle(self_, make_id(add_voice(clip, params, false)));
}

void audio_voice_pool::set_clip_limit(const hpp::uuid& clip_uid, int max_voices, float min_interval)
{
    if(max_voices <= 0 && min_interval <= 0.0f)
    {
        limits_.erase(clip_uid);
        return;
    }
    auto& limit = limits_[clip_uid];
    limit.max_voices = std::max(max_voices, 0);
    limit.min_interval = std::chrono::duration<float>(std::max(min_interval, 0.0f));
}

void audio_voice_pool::set_max_voices(int max_voices)
{
    max_voices_ = std::max(max_voices, 1);
}

auto audio_voice_pool::get_max_voices() const -> int
{
    return max_voices_;
}

void audio_voice_pool::set_listener_position(const math::vec3& position)
{
    listener_position_ = position;
}

void audio_voice_pool::stop(uint64_t id)
{
    if(find_voice(id))
    {
        release(uint32_t((id & slot_mask) - 1));
    }
}

void audio_voice_pool::pause(uint64_t id)
{
    if(auto v = find_voice(id))
    {
        v->is_paused = true;
        if(v->source)
        {
            v->source->pause();
        }
    }
}

void audio_voice_pool::resume(uint64_t id)
{
    if(auto v = find_voice(id))
    {
        v->is_paused = false;
        v->is_held = false;
        // Resuming a source that ended would play it again.
        if(v->source && v->source->is_paused())
        {
            v->source->resume();
        }
    }
}

auto audio_voice_pool::is_alive(uint64_t id) const -> bool
{
    return find_voice(id) != nullptr;
}

auto audio_voice_pool::is_playing(uint64_t id) const -> bool
{
    const auto v = find_voice(id);
    return v && !v->is_halted() && (!v->source || v->source->is_playing());
}

auto audio_voice_pool::is_paused(uint64_t id) const -> bool
{
    const auto v = find_voice(id);
    return v && v->is_halted();
}

auto audio_voice_pool::get_source(uint64_t id) const -> audio::source*
{
    const auto v = find_voice(id);
    return v ? v->source.get() : nullptr;
}

void audio_voice_pool::set_params(uint64_t id, const audio_voice_params& params)
{
    if(auto v = find_voice(id))
    {
        v->params = params;
        make_usable(v->params, v->is_one_shot);
    }
}

auto audio_voice_pool::get_params(uint64_t id) const -> const audio_voice_params*
{
    const auto v = find_voice(id);
    return v ? &v->params : nullptr;
}

void audio_voice_pool::set_volume(uint64_t id, float volume)
{
    if(auto v = find_voice(id))
    {
        v->params.volume = clamp_audio_gain(volume);
        v->fade.is_active = false;
    }
}

void audio_voice_pool::set_position(uint64_t id, const math::vec3& position)
{
    if(auto v = find_voice(id))
    {
        v->params.position = position;
    }
}

void audio_voice_pool::set_playback_position(uint64_t id, audio::duration_t position)
{
    if(auto v = find_voice(id))
    {
        if(v->source)
        {
            v->source->set_playback_position(position);
            return;
        }
        v->waiting_at = std::clamp(position, audio::duration_t{}, get_playback_duration(id));
    }
}

auto audio_voice_pool::get_playback_position(uint64_t id) const -> audio::duration_t
{
    const auto v = find_voice(id);
    if(!v)
    {
        return {};
    }
    return v->source ? v->source->get_playback_position() : v->waiting_at;
}

auto audio_voice_pool::get_playback_duration(uint64_t id) const -> audio::duration_t
{
    const auto v = find_voice(id);
    return v ? v->clip->get_info().duration : audio::duration_t{};
}

void audio_voice_pool::fade_to(uint64_t id, float volume, float seconds, bool stop_at_end)
{
    if(auto v = find_voice(id))
    {
        v->fade.start(v->params.volume, clamp_audio_gain(volume), seconds, stop_at_end);
    }
}

void audio_voice_pool::update(float fade_seconds, float mixed_seconds)
{
    for(uint32_t i = 0; i < uint32_t(voices_.size()); ++i)
    {
        if(voices_[i].is_alive())
        {
            advance(i, fade_seconds, mixed_seconds);
        }
    }
    give_sources();
}

/// Moves one voice on and frees it once it ended.
void audio_voice_pool::advance(uint32_t index, float fade_seconds, float mixed_seconds)
{
    auto& v = voices_[index];
    if(v.fade.is_active)
    {
        v.params.volume = clamp_audio_gain(v.fade.advance(fade_seconds));
        if(!v.fade.is_active && v.fade.stop_at_end)
        {
            release(index);
            return;
        }
    }
    v.gain = get_gain(v);
    if(!v.source)
    {
        // A new voice starts at this update, where it was set to.
        if(!advance_waiting(v, v.is_waiting ? mixed_seconds : 0.0f))
        {
            release(index);
        }
        return;
    }
    v.source->update(audio::duration_t(mixed_seconds));
    if(v.source->is_stopped())
    {
        release(index);
        return;
    }
    apply_to_source(v);
}

/// Moves a voice without a source through its clip as if it were heard.
/// @return False once it ended.
auto audio_voice_pool::advance_waiting(voice& v, float seconds) -> bool
{
    if(v.is_halted())
    {
        return true;
    }
    const audio::duration_t duration = v.clip->get_info().duration;
    v.waiting_at += audio::duration_t(seconds) * v.params.pitch;
    if(v.waiting_at < duration)
    {
        return true;
    }
    if(!v.params.loop || duration.count() <= 0.0)
    {
        return false;
    }
    v.waiting_at = audio::duration_t(std::fmod(v.waiting_at.count(), duration.count()));
    return true;
}

void audio_voice_pool::set_bus_gains(const bus_gains& gains)
{
    gains_ = gains;
}

void audio_voice_pool::pause_all()
{
    for(auto& v : voices_)
    {
        if(!v.is_alive() || v.is_paused)
        {
            continue;
        }
        v.is_held = true;
        if(v.source)
        {
            v.source->pause();
        }
    }
}

void audio_voice_pool::resume_all()
{
    for(auto& v : voices_)
    {
        if(v.is_held && !v.is_paused && v.source && v.source->is_paused())
        {
            v.source->resume();
        }
        v.is_held = false;
    }
}

void audio_voice_pool::stop_all()
{
    for(uint32_t i = 0; i < uint32_t(voices_.size()); ++i)
    {
        release(i);
    }
    limits_.clear();
}

void audio_voice_pool::release_unheard_voices()
{
    for(uint32_t i = 0; i < uint32_t(voices_.size()); ++i)
    {
        const auto& v = voices_[i];
        if(v.source && !v.params.loop && v.source->is_playing() && v.source->get_playback_position().count() <= 0)
        {
            release(i);
        }
    }
}

auto audio_voice_pool::get_live_count() const -> std::size_t
{
    return voices_.size() - free_slots_.size();
}

auto audio_voice_pool::get_heard_count() const -> std::size_t
{
    return std::size_t(std::count_if(voices_.begin(),
                                     voices_.end(),
                                     [](const voice& v)
                                     {
                                         return v.source != nullptr;
                                     }));
}

auto audio_voice_pool::get_gain(const voice& v) const -> float
{
    if(v.params.mute)
    {
        return 0.0f;
    }
    const auto bus = std::min<std::size_t>(std::size_t(v.params.bus), audio_bus_count - 1);
    const float mixed = v.params.volume * gains_[bus];
    // A source places only a clip in mono: one in stereo plays as it is, wherever it stands.
    const bool is_placed = v.params.spatial && v.clip->get_info().channels == 1;
    const float heard =
        is_placed ? v.params.attenuation.get_gain(math::distance(listener_position_, v.params.position)) : 1.0f;
    return clamp_audio_gain(mixed * heard);
}

void audio_voice_pool::apply_to_source(voice& v)
{
    const auto& params = v.params;
    // A 2D voice sits on the listener.
    const math::vec3 position = params.spatial ? params.position : math::vec3{0.0f, 0.0f, 0.0f};
    v.source->set_volume(v.gain);
    v.source->set_source_relative(!params.spatial);
    v.source->set_position({{position.x, position.y, position.z}});
    v.source->set_loop(params.loop);
    // Setting the pitch starts a source that reached its end again.
    if(v.source->get_pitch() != params.pitch)
    {
        v.source->set_pitch(params.pitch);
    }
}

void audio_voice_pool::release(uint32_t index)
{
    auto& v = voices_[index];
    if(!v.is_alive())
    {
        return;
    }
    if(v.source)
    {
        v.source->force_stop();
    }
    const auto next_generation = v.generation + 1;
    v = {};
    v.generation = next_generation;
    free_slots_.push_back(index);
}

} // namespace unravel
