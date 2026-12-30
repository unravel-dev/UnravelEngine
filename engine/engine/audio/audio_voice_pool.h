#pragma once
#include <engine/engine_export.h>

#include <engine/audio/audio_attenuation.h>
#include <engine/audio/audio_bus.h>
#include <engine/audio/audio_clip.h>
#include <engine/audio/volume_fade.h>

#include <hpp/optional.hpp>
#include <math/math.h>
#include <uuid/generate_uuid.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace audio
{
class source;
}

namespace unravel
{

class audio_voice_pool;

/// Highest playback rate a voice takes (1 = original pitch).
inline constexpr float audio_max_pitch = 5.0f;

/**
 * @brief Clamps a gain to 0..1. NaN becomes 0, so it never reaches the device as an invalid gain.
 */
auto clamp_audio_gain(float gain) -> float;

/**
 * @brief Clamps a playback rate to 0..audio_max_pitch.
 */
auto clamp_audio_pitch(float pitch) -> float;

/**
 * @brief What decides which voices are heard when more play than the voice cap allows.
 */
struct audio_voice_rank
{
    /// A voice nobody hears (silent, or paused by its owner) goes first.
    bool is_audible = true;
    /// Higher priority is kept.
    int priority = 0;
    /// Gain after the mixer and the distance, weighted for what the voice is: the lower one goes first.
    float loudness = 1.0f;
    /// A one-shot goes before an owner's voice that is as loud.
    bool is_one_shot = false;
    /// Play order: the older voice goes first.
    uint64_t serial = 0;
};

/**
 * @brief True when @p lhs matters less than @p rhs: at the voice cap it goes unheard first. The members of
 * audio_voice_rank decide in their order.
 */
auto is_freed_before(const audio_voice_rank& lhs, const audio_voice_rank& rhs) -> bool;

/**
 * @brief How a voice plays.
 */
struct audio_voice_params
{
    /// Gain before the bus and master gains, 0..1.
    float volume = 1.0f;
    /// Mixer bus the voice plays on.
    audio_bus bus = audio_bus::sfx;
    /// Higher priority is kept longer at the voice cap.
    int priority = 0;
    /// Whether the clip starts over at its end. A one-shot never does.
    bool loop = false;
    /// Playback rate, 0..5 (1 = original pitch).
    float pitch = 1.0f;
    /// A muted voice plays on in silence.
    bool mute = false;
    /// True plays at position in the world; false plays 2D at the listener.
    bool spatial = false;
    /// World position of a spatial voice.
    math::vec3 position{};
    /// How a spatial voice gets quieter with its distance to the listener. A clip in stereo keeps its gain.
    audio_attenuation attenuation{};
};

/**
 * @brief Owns one pooled voice. The voice stops when the handle is reset, destroyed or assigned over.
 * Copies are empty: a voice has one owner. Every call does nothing once the voice ended or the pool is gone.
 *
 * A voice gets its source at the pool's next update. At the voice cap it can go without one: it is alive all the
 * same, counts on through its clip without a sound and is heard again as soon as it gets a source.
 */
class audio_voice_handle
{
public:
    audio_voice_handle() = default;
    ~audio_voice_handle();
    audio_voice_handle(const audio_voice_handle& rhs) noexcept;
    auto operator=(const audio_voice_handle& rhs) -> audio_voice_handle&;
    audio_voice_handle(audio_voice_handle&& rhs) noexcept;
    auto operator=(audio_voice_handle&& rhs) noexcept -> audio_voice_handle&;

    auto is_alive() const -> bool;
    auto is_playing() const -> bool;
    auto is_paused() const -> bool;
    void pause();
    void resume();
    void set_params(const audio_voice_params& params);
    void set_volume(float volume);
    void set_position(const math::vec3& position);
    void set_playback_position(audio::duration_t position);
    auto get_playback_position() const -> audio::duration_t;
    auto get_playback_duration() const -> audio::duration_t;
    /// Stops the voice and empties the handle.
    void reset();

    /// The source that plays the voice; null when it ended or waits for one.
    auto get_source() const -> audio::source*;

private:
    friend class audio_voice_pool;
    audio_voice_handle(std::weak_ptr<audio_voice_pool*> pool, uint64_t id);
    auto get_pool() const -> audio_voice_pool*;

    std::weak_ptr<audio_voice_pool*> pool_;
    uint64_t id_ = 0;
};

/**
 * @brief Every voice the engine plays: entity-less one-shots and the voices audio source components hold through an
 * audio_voice_handle. A voice is addressed by an id (slot + generation), so an id of a finished voice is harmless.
 *
 * The calls only state what should play and how. update, once a frame after everything that plays or moves a sound,
 * applies it: at most max_voices voices have a source and are heard, the ones is_freed_before ranks last. A one-shot
 * without a source ends there; an owner's voice waits for one.
 */
class audio_voice_pool
{
public:
    /// Effective (master x bus) gain of every bus.
    using bus_gains = std::array<float, audio_bus_count>;

    /**
     * @param max_voices The most voices heard at once, at least 1.
     */
    explicit audio_voice_pool(int max_voices);
    ~audio_voice_pool();
    audio_voice_pool(const audio_voice_pool&) = delete;
    auto operator=(const audio_voice_pool&) -> audio_voice_pool& = delete;

    /**
     * @brief Plays @p clip once. Returns the voice id, or 0 when the clip has no sound or its limit refused it. A
     * refused one-shot frees nothing.
     */
    auto play(const std::shared_ptr<audio_clip>& clip, const hpp::uuid& clip_uid, const audio_voice_params& params)
        -> uint64_t;

    /**
     * @brief Plays @p clip for an owner. The handle is empty when the clip has no sound.
     */
    auto acquire(const std::shared_ptr<audio_clip>& clip, const audio_voice_params& params) -> audio_voice_handle;

    /**
     * @brief Limits how often @p clip_uid plays as a one-shot: at most @p max_voices at once (the oldest
     * stops for a new one; 0 = no limit) and no new one within @p min_interval seconds of the last.
     */
    void set_clip_limit(const hpp::uuid& clip_uid, int max_voices, float min_interval);

    /// Sets how many voices are heard at once, at least 1.
    void set_max_voices(int max_voices);
    auto get_max_voices() const -> int;
    /// Sets where the voices are heard from.
    void set_listener_position(const math::vec3& position);

    void stop(uint64_t id);
    void pause(uint64_t id);
    void resume(uint64_t id);
    /// Whether the voice has not ended: it plays, or is paused by its owner or with the game.
    auto is_alive(uint64_t id) const -> bool;
    /// Whether the voice moves through its clip, heard or waiting for a source.
    auto is_playing(uint64_t id) const -> bool;
    auto is_paused(uint64_t id) const -> bool;
    /// The source that plays the voice; null when it ended or waits for one.
    auto get_source(uint64_t id) const -> audio::source*;
    /// Changes the voice's settings. A running fade goes on.
    void set_params(uint64_t id, const audio_voice_params& params);
    /// The voice's settings; null when it ended.
    auto get_params(uint64_t id) const -> const audio_voice_params*;
    /// Sets the gain before the bus and master gains; ends a running fade.
    void set_volume(uint64_t id, float volume);
    void set_position(uint64_t id, const math::vec3& position);
    void set_playback_position(uint64_t id, audio::duration_t position);
    auto get_playback_position(uint64_t id) const -> audio::duration_t;
    auto get_playback_duration(uint64_t id) const -> audio::duration_t;
    void fade_to(uint64_t id, float volume, float seconds, bool stop_at_end);

    /**
     * @brief Advances fades and waiting voices, frees finished ones, applies every setting and hands the sources to
     * the voices that matter most.
     * @param fade_seconds Unscaled time since the last update.
     * @param mixed_seconds How long the device mixed since the last update: waiting voices keep up with the heard ones.
     */
    void update(float fade_seconds, float mixed_seconds);

    void set_bus_gains(const bus_gains& gains);
    /// Pauses every playing voice (the game paused); a voice paused already is left as it is.
    void pause_all();
    /// Starts again the voices pause_all paused; one paused on its own, by a script or a Video Player, stays paused.
    void resume_all();
    /// Stops every voice and forgets the clip limits (a play session ended).
    void stop_all();

    /**
     * @brief Ends the non-looping voices that have not played a sample yet, as if they had finished. Nothing
     * mixes while the device is lost, so they would wait for it and all start together, long after the moment
     * they were for. Loops and voices already under way wait and carry on.
     */
    void release_unheard_voices();

    /// Voices that have not ended, with or without a source.
    auto get_live_count() const -> std::size_t;
    /// Voices with a source, at most get_max_voices().
    auto get_heard_count() const -> std::size_t;

private:
    struct voice
    {
        auto is_alive() const -> bool;
        /// Paused by its owner or with the game.
        auto is_halted() const -> bool;

        /// Null until the first update and while the voice waits for one.
        std::unique_ptr<audio::source> source;
        /// Null in a free slot. Kept alive here: a source only points at the sound it plays.
        std::shared_ptr<audio_clip> clip;
        /// Clip of a one-shot, for its clip limit.
        hpp::uuid clip_uid{};
        audio_voice_params params{};
        volume_fade fade{};
        /// Gain after the mixer and the distance, as of the last update.
        float gain = 0.0f;
        /// Where in the clip a voice without a source is.
        audio::duration_t waiting_at{};
        uint32_t generation = 1;
        /// Play order, for oldest-first freeing.
        uint64_t serial = 0;
        bool is_one_shot = true;
        /// An update left it without a source.
        bool is_waiting = false;
        /// Paused by its owner.
        bool is_paused = false;
        /// Paused by pause_all, which resume_all starts again.
        bool is_held = false;
    };

    struct clip_limit
    {
        int max_voices = 0;
        std::chrono::duration<float> min_interval{0.0f};
        std::chrono::steady_clock::time_point last_start{};
        bool has_started = false;
    };

    /// A voice that would play on a source if it got one.
    struct candidate
    {
        audio_voice_rank rank;
        uint32_t index = 0;
    };

    using time_point = std::chrono::steady_clock::time_point;

    static auto get_rank(const voice& v) -> audio_voice_rank;
    static auto is_candidate(const voice& v) -> bool;
    static auto advance_waiting(voice& v, float seconds) -> bool;
    static void apply_to_source(voice& v);
    auto find_voice(uint64_t id) -> voice*;
    auto find_voice(uint64_t id) const -> const voice*;
    auto make_id(uint32_t index) const -> uint64_t;
    auto is_start_allowed(const hpp::uuid& clip_uid, time_point now) const -> bool;
    void mark_started(const hpp::uuid& clip_uid, time_point now);
    void free_clip_overflow(const hpp::uuid& clip_uid);
    auto add_voice(const std::shared_ptr<audio_clip>& clip, const audio_voice_params& params, bool is_one_shot)
        -> uint32_t;
    void advance(uint32_t index, float fade_seconds, float mixed_seconds);
    auto get_gain(const voice& v) const -> float;
    void give_sources();
    auto rank_candidates() -> std::size_t;
    void settle_voices_without_source();
    auto start(voice& v) -> bool;
    auto create_source() -> std::unique_ptr<audio::source>;
    void take_source(uint32_t index);
    void release(uint32_t index);

    std::vector<voice> voices_;
    std::vector<uint32_t> free_slots_;
    /// Scratch of give_sources.
    std::vector<candidate> candidates_;
    std::unordered_map<hpp::uuid, clip_limit> limits_;
    bus_gains gains_{1.0f, 1.0f, 1.0f};
    math::vec3 listener_position_{0.0f, 0.0f, 0.0f};
    int max_voices_ = 1;
    uint64_t next_serial_ = 1;
    /// Whether the last source could not be created, so that a device without sources is reported once.
    bool has_source_problem_ = false;
    /// Handles hold a weak reference to this, so a handle that outlives the pool does nothing.
    std::shared_ptr<audio_voice_pool*> self_;
};

} // namespace unravel
