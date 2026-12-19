#pragma once
#include <engine/engine_export.h>

#include <engine/video/video_clip.h>

#include <hpp/optional.hpp>
#include <hpp/span.hpp>

#include <cstdint>

namespace unravel
{

/// The access units one update hands the video decoder: [first, end) in decode order.
struct video_batch
{
    std::uint32_t first{};
    std::uint32_t end{};
    /// The decoder starts over at @ref first, a key picture: the first batch of a clip, and the first after a seek
    /// back, a seek past what the decoder has, or a loop.
    bool restart{};
    /// Every access unit of the clip has gone to the decoder, this batch's included.
    bool is_complete{};

    auto empty() const -> bool
    {
        return first == end;
    }
};

/**
 * @brief The clock of a playing Video Clip and the access units its decoder needs, without the GPU.
 *
 * The decoder gets each unit once, in decode order, when the clock comes within the look-ahead of the unit's time.
 * A seek back, a seek past the units the decoder has, and a loop restart it at the key picture at or before the new
 * time. The playback views the units it is reset with: their owner keeps them while it plays.
 */
class ENGINE_EXPORT video_playback
{
public:
    /// How far ahead of the clock units go to the decoder, in microseconds.
    static constexpr std::int64_t lookahead_us = 1000000;

    /// Starts over on @p units (decode order) lasting @p duration_us: paused at time 0, the next batch restarting.
    void reset(hpp::span<const video_access_unit> units, std::int64_t duration_us);

    /// Runs the clock; a clip paused on its last picture starts over.
    void play();
    /// Stops the clock where it is.
    void pause();
    /// Pauses at time 0.
    void stop();
    /// Moves the clock to @p time_us, clamped to the clip, playing or paused as it was.
    void seek(std::int64_t time_us);
    /// Whether the clip starts over at its end instead of pausing on its last picture.
    void set_loop(bool loop);
    /// The clock's rate: 1 is real time, 0.5 half speed. Below 0 counts as 0.
    void set_speed(float speed);

    /**
     * @brief Advances the clock by @p elapsed_us of real time times the speed while playing, and takes the units the
     * decoder needs next. At the end a looping clip starts over; another pauses on its last picture.
     */
    auto advance(std::int64_t elapsed_us) -> video_batch;

    /// Where the clock is, in microseconds from the first picture.
    auto get_time_us() const -> std::int64_t;
    /// The clip's length in microseconds, from the first picture's start to the last picture's end.
    auto get_duration_us() const -> std::int64_t;
    /// Whether the clock runs.
    auto is_playing() const -> bool;
    /// Whether the clip starts over at its end.
    auto is_looping() const -> bool;
    /// The clock's rate: 1 is real time.
    auto get_speed() const -> float;

private:
    /// Moves the clock by @p elapsed_us times the speed while playing; at the end it loops or pauses.
    void advance_clock(std::int64_t elapsed_us);
    /// The units within the look-ahead of the clock that the decoder does not have yet.
    auto take_batch() -> video_batch;
    /// The unit decoding restarts at for @p time_us: the last key picture at or before it.
    auto find_key_at_or_before(std::int64_t time_us) -> std::uint32_t;
    void restart_at(std::int64_t time_us);

    /// Where the last key search ended, which a search for a later time goes on from.
    struct key_search
    {
        std::int64_t time_us{-1};
        /// The first unit shown after that time.
        std::uint32_t end{};
        std::uint32_t key{};
    };

    hpp::span<const video_access_unit> units_;
    key_search key_search_;
    std::int64_t duration_us_{};
    std::int64_t time_us_{};
    /// The next unit to hand the decoder.
    std::uint32_t next_{};
    float speed_{1.0f};
    /// The next batch restarts the decoder.
    bool restart_{true};
    bool playing_{false};
    bool loop_{false};
};

/**
 * @brief Tells the updates in which a video decoder's texture may show another picture, so a copy of it runs only
 * then.
 *
 * The picture can change in an update that moved the clock or handed the decoder units, and after it while the
 * decoder catches up. A decoder that moves a call at a time may take an update for each unit, and one on its own
 * thread (Android's) takes real time: a device that plays the clip decodes a unit at least as fast as the clip shows
 * a picture. The picture may change until both have passed. A paused clip whose decoder has caught up keeps its
 * picture.
 */
class ENGINE_EXPORT video_picture_watch
{
public:
    /// Updates a decoder may take to hand back a picture after the units that make it.
    static constexpr std::uint32_t delay_updates = 8;
    /// Real time a decoder may take to start and hand back a picture after the units that make it, in microseconds.
    static constexpr std::int64_t delay_us = 100000;

    video_picture_watch() = default;
    /// A watch on a clip that shows a picture every @p unit_us microseconds.
    explicit video_picture_watch(std::int64_t unit_us);

    /// Notes an update at the real time @p now_us (microseconds on a steady clock) that left the clock at @p time_us
    /// and handed the decoder @p unit_count units.
    void note_update(std::int64_t time_us, std::uint32_t unit_count, std::int64_t now_us);
    /// Whether the picture may have changed in the last update noted.
    auto may_have_changed() const -> bool;

private:
    /// The real time a decoder that plays the clip takes at most for each unit, in microseconds.
    std::int64_t unit_us_{};
    /// The clock's time after the last update noted; none before the first.
    hpp::optional<std::int64_t> time_us_;
    /// The updates, the last one noted included, in which the picture may still change.
    std::uint32_t changing_updates_{};
    /// The real time of the last update noted, and until when the picture may still change.
    std::int64_t now_us_{};
    std::int64_t changing_until_us_{};
};

/// How far a sound may fall behind the video that follows it before the video moves back to it, in microseconds.
inline constexpr std::int64_t video_follow_hold_us = 250000;

/**
 * @brief The time a video that follows a sound shows, from its time @p video_us and the sound's @p audio_us: the
 * sound's time, except while the sound is less than video_follow_hold_us behind, when the video holds where it is
 * until the sound catches up. A move back starts the decoder over at a key picture; a hold costs nothing.
 */
ENGINE_EXPORT auto get_followed_video_time(std::int64_t video_us, std::int64_t audio_us) -> std::int64_t;

} // namespace unravel
