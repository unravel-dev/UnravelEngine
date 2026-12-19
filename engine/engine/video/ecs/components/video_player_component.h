#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/ecs/components/basic_component.h>
#include <engine/frame_times.h>
#include <engine/video/video_clip.h>
#include <engine/video/video_stream.h>
#include <graphics/texture.h>
#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>

#include <cstdint>
#include <memory>

namespace unravel
{
class audio_source_component;

/**
 * @class video_player_component
 * @brief Plays a Video Clip into a Render Texture while the game runs, so a material, a UI image or a script shows it.
 *
 * Its settings are saved. The decoder exists only in play: from the first play, at the start of play with Auto Play,
 * until a stop, the end of play or the entity going inactive. The video system advances it each frame on game time and
 * copies its picture into the Target.
 *
 * A clip holds no sound: the Audio Source of another entity plays it. The player starts, pauses, stops, moves and
 * loops that sound with the video and plays it at the video's speed, and while the sound plays the video follows it.
 */
class ENGINE_EXPORT video_player_component : public component_crtp<video_player_component>
{
public:
    /// The fastest a clip plays, in times real time.
    static constexpr float max_speed = 4.0f;

    /// Sets the clip it plays. A playing player starts the new clip from its beginning once it loads.
    void set_clip(const asset_handle<video_clip>& clip);
    /// The clip it plays.
    auto get_clip() const -> const asset_handle<video_clip>&;

    /// Sets the Render Texture the pictures are copied into.
    void set_target(const asset_handle<gfx::texture>& target);
    /// The Render Texture the pictures are copied into.
    auto get_target() const -> const asset_handle<gfx::texture>&;

    /// Sets whether the clip starts playing when play starts, or when the entity becomes active in play.
    void set_autoplay(bool on);
    /// Whether the clip starts playing when play starts.
    auto get_autoplay() const -> bool;

    /// Sets whether the clip starts over at its end instead of stopping on its last picture.
    void set_loop(bool on);
    /// Whether the clip starts over at its end.
    auto is_looping() const -> bool;

    /// Sets how fast the clip plays: 1 is real time, 0.5 half speed. Clamped to [0, max_speed].
    void set_speed(float speed);
    /// How fast the clip plays.
    auto get_speed() const -> float;

    /// Sets the entity whose Audio Source plays the video's sound; an empty handle plays none. In play, the sound the
    /// old entity played for the video stops, and the new one plays from the video's time while the video plays.
    void set_audio_source(entt::handle entity);
    /// The entity whose Audio Source plays the video's sound.
    auto get_audio_source() const -> entt::handle;

    /**
     * @brief Plays the clip: opens its decoder first, once the clip has loaded. A clip still loading starts when it
     * finishes; one this device cannot decode logs why and does not play.
     */
    void play();
    /// Holds the picture where it is; play() goes on from there.
    void pause();
    /// Closes the decoder: the next play() starts the clip from its beginning.
    void stop();
    /// Whether the clip's clock runs.
    auto is_playing() const -> bool;
    /// Whether the clip plays or waits to: play() was called, or play began with Auto Play on, and no pause() or
    /// stop() since.
    auto is_play_requested() const -> bool;
    /// Where the clip is, in seconds from its first picture; where it starts while it waits to; 0 while stopped.
    auto get_time() const -> double;
    /// Moves a playing or paused clip to @p seconds from its first picture, clamped to its length. A clip that waits to
    /// start (it is loading, or Auto Play has not started it yet) starts there. A stopped player ignores it.
    void set_time(double seconds);

    /**
     * @brief Play starts for this player: its first update plays the clip if Auto Play is on then. A player loaded in
     * play is made before its settings load, so Auto Play is read when it runs, not here.
     */
    void on_play_begin();

    /**
     * @brief Plays the clip when play began with Auto Play on, starts a play that waits for its clip, then advances
     * the clock by the frame's game time, or to its sound's time while the Audio Source plays, and hands the decoder
     * the pictures it needs. Once a frame, on the graphics API thread.
     */
    void update(const frame_times& times);

    /// The texture the decoder writes; null while stopped.
    auto get_video_texture() const -> gfx::texture::ptr;
    /// The number of the picture in that texture (video_stream::get_picture_version); zero while stopped.
    auto get_video_picture_version() const -> std::uint64_t;

private:
    /// What a player holds in play. A copy of the component starts without it, as a new player does.
    struct runtime_state
    {
        runtime_state() = default;
        runtime_state(const runtime_state& /*rhs*/) noexcept
        {
        }
        auto operator=(const runtime_state& /*rhs*/) -> runtime_state&
        {
            return *this = runtime_state{};
        }
        runtime_state(runtime_state&&) noexcept = default;
        auto operator=(runtime_state&&) noexcept -> runtime_state& = default;

        /// The decoder and the clock; null while stopped.
        std::unique_ptr<video_stream> stream;
        /// play() was called and the clip has not started yet: it is still loading.
        bool play_pending{};
        /// Play began and the first update has not read Auto Play yet.
        bool auto_play_due{};
        /// The clip failed to open and said why: it does not say it again until the clip changes.
        bool open_failed{};
        /// The time, in seconds, set while the clip waited to start: it starts there.
        hpp::optional<double> start_time;
    };

    /// How opening the decoder went.
    enum class open_result : std::uint8_t
    {
        opened,
        /// The clip is still loading.
        waiting,
        /// There is no clip, its load failed, or this device cannot decode it.
        failed,
    };

    /// Opens the decoder on the clip, unless it is open.
    auto open_stream() -> open_result;
    /// Stops the player when its stream closed while it played, as a page's video element does when the browser
    /// stops playing the file, and logs why.
    void stop_closed_stream();
    /// Turns a due Auto Play into a play request when Auto Play is on.
    void take_auto_play();
    /// Starts the clip when play() waits for it and it can open.
    void start_pending_play();
    /// The Audio Source that plays the video's sound; null when there is none.
    auto get_audio() const -> audio_source_component*;
    /// The Audio Source plays the sound from the video's time, looping and at the speed it does.
    void play_audio();
    /// Moves the sound to the video's time: plays it from there while the video plays.
    void move_audio();

    asset_handle<video_clip> clip_;
    asset_handle<gfx::texture> target_;
    entt::handle audio_source_;
    bool auto_play_{true};
    bool loop_{false};
    float speed_{1.0f};
    runtime_state runtime_;
};

/**
 * @brief Why the Audio Source entity @p entity of a Video Player plays no sound, as a sentence; empty when it plays the
 * sound or none is set.
 */
ENGINE_EXPORT auto find_video_audio_problem(entt::handle entity) -> hpp::string_view;

} // namespace unravel
