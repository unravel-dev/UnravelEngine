#pragma once
#include <engine/engine_export.h>

#include <engine/audio/audio_attenuation.h>
#include <engine/audio/audio_bus.h>
#include <engine/audio/audio_clip.h>
#include <engine/audio/audio_voice_pool.h>
#include <engine/audio/volume_fade.h>
#include <engine/ecs/components/basic_component.h>
#include <math/math.h>

#include <cstdint>
#include <memory>

namespace unravel
{

/**
 * @class audio_source_component
 * @brief Class that contains core data for audio sources.
 */
class audio_source_component : public component_crtp<audio_source_component>
{
public:
    audio_source_component();

    /**
     * @brief Plays a source that is set to autoplay and has not started since it became active.
     */
    void start_autoplay();

    /**
     * @brief Moves the voice (the audio system calls it with the entity's position).
     * @param position The world position.
     */
    void set_position(const math::vec3& position);

    /**
     * @brief Called when audio playback begins.
     */
    void on_play_begin();

    /**
     * @brief Called when audio playback ends.
     */
    void on_play_end();

    /**
     * @brief Sets whether the audio source should loop.
     * @param on True to loop, false otherwise.
     */
    void set_loop(bool on);

    /**
     * @brief Sets the volume of the audio source.
     * @param volume The volume level. Valid range: [0.0, 1.0].
     */
    void set_volume(float volume);

    /**
     * @brief Ramps the volume to @p volume over @p seconds of unscaled time, then stops the
     * source when @p stop_at_end. A later set_volume or fade replaces it.
     */
    void fade_to(float volume, float seconds, bool stop_at_end);

    /**
     * @brief Advances a running fade by @p seconds of unscaled time (the audio system calls it).
     */
    void update_fade(float seconds);

    /**
     * @brief Sets the pitch of the audio source.
     * @param pitch The pitch level. Valid range: [0.0, 5.0].
     */
    void set_pitch(float pitch);

    /**
     * @brief Sets how a spatial source gets quieter between the ends of its range.
     */
    void set_falloff(audio_falloff falloff);

    /**
     * @brief Gets how a spatial source gets quieter between the ends of its range.
     */
    auto get_falloff() const -> audio_falloff;

    /**
     * @brief Sets the gain over the range that the custom falloff follows: 0 is the min distance, 1 the max distance.
     */
    void set_falloff_curve(const math::gradient<float>& curve);

    /**
     * @brief Gets the gain over the range that the custom falloff follows.
     */
    auto get_falloff_curve() const -> const math::gradient<float>&;

    /**
     * @brief Sets how strongly the linear and the logarithmic falloff act.
     * @param rolloff The volume rolloff factor. Valid range: [0.0, 10.0].
     */
    void set_volume_rolloff(float rolloff);

    /**
     * @brief Sets the distances a spatial source fades between.
     * @param range Full volume up to min, the end of the falloff at max. min should be <= max and both >= 0.0.
     */
    void set_range(const frange_t& range);

    /**
     * @brief Sets whether the audio source should autoplay.
     * @param on True to autoplay, false otherwise.
     */
    void set_autoplay(bool on);

    /**
     * @brief Gets whether the audio source is set to autoplay.
     * @return True if autoplay is enabled, false otherwise.
     */
    auto get_autoplay() const -> bool;

    /**
     * @brief Gets the volume of the audio source.
     * @return The volume level.
     */
    auto get_volume() const -> float;

    /**
     * @brief Gets the pitch of the audio source.
     * @return The pitch level.
     */
    auto get_pitch() const -> float;

    /**
     * @brief Gets the volume rolloff factor of the audio source.
     * @return The volume rolloff factor.
     */
    auto get_volume_rolloff() const -> float;

    /**
     * @brief Gets the range of the audio source.
     * @return A constant reference to the range.
     */
    auto get_range() const -> const frange_t&;

    /**
     * @brief Sets the playback position of the audio source.
     * @param offset The playback position offset.
     */
    void set_playback_position(audio::duration_t offset);

    /**
     * @brief Gets the playback position of the audio source.
     * @return The playback position.
     */
    auto get_playback_position() const -> audio::duration_t;

    /**
     * @brief Gets the total playback duration of the audio source.
     * @return The playback duration.
     */
    auto get_playback_duration() const -> audio::duration_t;

    /**
     * @brief Plays the clip from its start, heard from the audio system's next update. At the voice cap it can go
     * unheard: it plays on and is heard once there is room.
     * @return False without a playable clip.
     */
    auto play() -> bool;

    /**
     * @brief Stops playing the audio source.
     */
    void stop();

    /**
     * @brief Pauses the audio source.
     */
    void pause();

    /**
     * @brief Resumes playing the audio source.
     */
    void resume();

    /**
     * @brief Sets whether the audio source is muted.
     * @param mute True to mute, false otherwise.
     */
    void set_mute(bool mute);

    /**
     * @brief Checks if the audio source is muted.
     * @return True if muted, false otherwise.
     */
    auto is_muted() const -> bool;

    /**
     * @brief Checks if the audio source is currently playing.
     * @return True if playing, false otherwise.
     */
    auto is_playing() const -> bool;

    /**
     * @brief Checks if the audio source is currently paused.
     * @return True if paused, false otherwise.
     */
    auto is_paused() const -> bool;

    /**
     * @brief Checks if the audio source is set to loop.
     * @return True if looping, false otherwise.
     */
    auto is_looping() const -> bool;

    /**
     * @brief Sets whether the source is spatial (3D world) or relative/2D (UI/music).
     * @param spatial True for world-space attenuation; false for listener-relative. A clip in stereo plays as it is.
     */
    void set_spatial(bool spatial);

    /**
     * @brief Gets whether the source is spatial (3D).
     */
    auto is_spatial() const -> bool;

    /**
     * @brief Sets the mixer bus for this source.
     */
    void set_bus(audio_bus bus);

    /**
     * @brief Gets the mixer bus for this source.
     */
    auto get_bus() const -> audio_bus;

    /**
     * @brief Sets the priority at the voice cap: a higher value is heard before a lower one, however loud that is.
     */
    void set_priority(int priority);

    /**
     * @brief Gets the priority at the voice cap.
     */
    auto get_priority() const -> int;

    /**
     * @brief Whether the voice can be heard: it plays or is paused, and does not wait for a source at the voice cap.
     */
    auto has_source() const -> bool;

    /**
     * @brief Sets the audio clip for the audio source.
     * @param sound The audio clip to set.
     */
    void set_clip(const asset_handle<audio_clip>& clip);

    /**
     * @brief Gets the audio clip of the audio source.
     * @return The asset handle to the audio clip.
     */
    auto get_clip() const -> const asset_handle<audio_clip>&;

private:
    bool auto_play_ = false;                ///< Indicates if the audio source should autoplay.
    audio_voice_params params_{};           ///< How the source plays, and where the entity is.
    audio_voice_handle voice_;              ///< The pooled voice playing the clip; empty while stopped.
    asset_handle<audio_clip> sound_;        ///< The audio clip bound to the audio source.
    volume_fade fade_{};                    ///< Volume ramp started by fade_to.

    bool auto_play_consumed_ = true;     ///< Indicates if the audio source should autoplay.
};

} // namespace unravel
