#pragma once
#include <engine/engine_export.h>

#include <engine/audio/audio_bus.h>
#include <engine/audio/audio_device_watch.h>
#include <engine/audio/audio_voice_pool.h>
#include <engine/audio/volume_fade.h>
#include <engine/assets/asset_handle.h>
#include <audiopp/device.h>
#include <base/basetypes.hpp>
#include <cmd_line/parser.h>
#include <context/context.hpp>
#include <engine/frame_times.h>
#include <chrono>
#include <cstddef>
#include <memory>

namespace unravel
{

/**
 * @class audio_system
 * @brief Manages the audio operations and integrates with the audio backend.
 */
class audio_system
{
public:
    /**
     * @brief Registers the command line options the audio system reads.
     */
    explicit audio_system(cmd_line::parser& parser);

    /**
     * @brief Initializes the audio system with the given context.
     * @param ctx The context to initialize with.
     * @param parser Chooses the audio backend with --audio-backend, over the build's default.
     * @return True if initialization was successful, false otherwise.
     */
    auto init(rtti::context& ctx, const cmd_line::parser& parser) -> bool;

    /**
     * @brief Deinitializes the audio system with the given context.
     * @param ctx The context to deinitialize.
     * @return True if deinitialization was successful, false otherwise.
     */
    auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Sets the master mixer gain applied to every source.
     * @param volume Gain in [0, 1].
     */
    void set_master_volume(float volume);

    /**
     * @brief Gets the master mixer gain.
     */
    auto get_master_volume() const -> float;

    /**
     * @brief Sets a bus gain (SFX / Music / UI).
     * @param bus Target bus.
     * @param volume Gain in [0, 1].
     */
    void set_bus_volume(audio_bus bus, float volume);

    /**
     * @brief Gets a bus gain.
     */
    auto get_bus_volume(audio_bus bus) const -> float;

    /**
     * @brief Combined master * bus gain for a source bus.
     */
    auto get_effective_bus_gain(audio_bus bus) const -> float;

    /**
     * @brief Ramps a bus gain to @p target over @p seconds of unscaled time. A later
     * set_bus_volume or fade replaces it.
     */
    void fade_bus_volume(audio_bus bus, float target, float seconds);

    /**
     * @brief Plays @p clip once on a pooled voice, without an entity.
     * @return The voice id for the voice calls of get_voices(), or 0 when it did not play.
     */
    auto play_one_shot(const asset_handle<audio_clip>& clip, const audio_voice_params& params) -> uint64_t;

    /**
     * @brief Every playing source: one-shots (stop, fade, pitch, per-clip limits) and the voices audio
     * source components hold. It applies the voice cap.
     */
    auto get_voices() -> audio_voice_pool&;

private:
    /**
     * @brief Takes the voice cap over from the project's settings.
     */
    void apply_settings(rtti::context& ctx);

    /**
     * @brief Moves the listener and the sources to their entities.
     */
    void update_positions(rtti::context& ctx, const frame_times& times);

    /**
     * @brief Stores a bus gain and re-applies the mixer to every source and voice.
     */
    void apply_bus_volume(audio_bus bus, float volume);

    /**
     * @brief Pushes the effective bus gains to every voice.
     */
    void refresh_voice_gains();

    /**
     * @brief Advances the fades of the buses and the sources by unscaled time.
     */
    void update_fades(rtti::context& ctx, float seconds);

    /**
     * @brief How long the device mixed since the last call. It runs on through a long frame, and stands still while it
     * is lost or the application is in the background. Measured between the calls, not taken from the frame: a sound
     * starts in the middle of one.
     */
    auto take_mixed_seconds() -> float;

    /**
     * @brief Reopens the audio device after it went away, retrying until one opens. The sources keep
     * their positions meanwhile, and the voices nobody has heard yet end.
     * @param seconds Real time since the last frame.
     */
    void update_device_connection(float seconds);

    /**
     * @brief Plays the sources that autoplay, so that scripts find them playing.
     * @param ctx The context for the update.
     * @param times The frame's times.
     */
    void on_frame_update(rtti::context& ctx, const frame_times& times);

    /**
     * @brief Applies what the frame played, moved and changed, and decides which sounds are heard.
     * @param ctx The context for the update.
     * @param times The frame's times: listeners follow the scaled time, fades the unscaled one.
     */
    void on_frame_update_audio(rtti::context& ctx, const frame_times& times);

    /**
     * @brief Called when playback begins.
     * @param ctx The context for the playback.
     */
    void on_play_begin(rtti::context& ctx);

    /**
     * @brief Called when playback ends.
     * @param ctx The context for the playback.
     */
    void on_play_end(rtti::context& ctx);

    /**
     * @brief Called when playback is paused.
     * @param ctx The context for the playback.
     */
    void on_pause(rtti::context& ctx);

    /**
     * @brief Called when playback is resumed.
     * @param ctx The context for the playback.
     */
    void on_resume(rtti::context& ctx);

    /**
     * @brief Pauses the audio device while the application is in the background.
     * @param ctx The engine context.
     */
    void on_app_enter_background(rtti::context& ctx);

    /**
     * @brief Resumes the audio device when the application is back in the foreground.
     * @param ctx The engine context.
     */
    void on_app_enter_foreground(rtti::context& ctx);

    /// Sentinel value to manage shared resources.
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    /// The audio device used for playback.
    std::unique_ptr<audio::device> device_;
    /// Whether the device went away, and when to try reopening it.
    audio_device_watch device_watch_;
    /// Whether the device stood still in the background since the last frame.
    bool was_device_paused_ = false;
    /// When take_mixed_seconds was last called.
    std::chrono::steady_clock::time_point last_mix_time_ = std::chrono::steady_clock::now();
    /// After the device: the voices release their sources before the device closes. The settings give the cap.
    audio_voice_pool voices_{1};
    float master_volume_ = 1.0f;
    float bus_volumes_[audio_bus_count] = {1.0f, 1.0f, 1.0f};
    volume_fade bus_fades_[audio_bus_count] = {};
};

} // namespace unravel
