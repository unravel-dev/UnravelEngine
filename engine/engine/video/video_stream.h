#pragma once
#include <engine/engine_export.h>

#include <engine/video/video_clip.h>
#include <engine/video/video_element.h>
#include <engine/video/video_playback.h>

#include <graphics/device_caps.h>
#include <graphics/texture.h>

#include <cstdint>
#include <memory>
#include <string>

namespace unravel
{

/**
 * @brief Plays a Video Clip into a texture: the GPU's video decoder writes each picture the clock reaches, or in a
 * browser the page's video element plays the clip's source file and its pictures are copied in.
 *
 * Opening creates the decoder (or the element) and its texture; each update advances the clock and hands the decoder,
 * in one batch, the pictures it needs next, then the time to show, or moves the element after the clock. Every call
 * is made on the graphics API thread. The stream shares the clip, so the clip lives as long as it plays.
 */
class ENGINE_EXPORT video_stream
{
public:
    video_stream() = default;
    video_stream(const video_stream&) = delete;
    auto operator=(const video_stream&) -> video_stream& = delete;
    ~video_stream();

    /**
     * @brief Opens @p clip paused at its start: checks this device decodes it, then creates the decoder (or for a
     * browser clip the page's video element) and its texture.
     * @return False when the device cannot play it; @ref get_error says why.
     */
    auto open(std::shared_ptr<const video_clip> clip) -> bool;

    /// Destroys the decoder or the element, and the texture, and lets go of the clip.
    void close();

    /// Whether the decoder and its texture exist: the last open succeeded and no close came since.
    auto is_open() const -> bool;

    /**
     * @brief Advances the clock by @p elapsed_us and hands the decoder what it needs. Once per frame. A page's video
     * element that stops playing the file closes the stream; @ref get_error says why.
     * @param time_scale How fast @p elapsed_us runs against real time, which a page's video element plays at: 0
     * holds the element where the clock is.
     */
    void update(std::int64_t elapsed_us, float time_scale = 1.0f);

    /**
     * @brief Moves the clock to a sound's time @p sound_us and hands the decoder what it needs, in place of update.
     * The decoder's picture holds while the sound is less than video_follow_hold_us behind it; the page's video
     * element follows the sound's time.
     */
    void follow(std::int64_t sound_us);

    /// The clock and the controls: play, pause, seek, loop, speed.
    auto get_playback() -> video_playback&;

    /// The texture the decoder writes; null while closed.
    auto get_texture() const -> const gfx::texture::ptr&;

    /// Why the last open failed, or why a page's video element stopped the stream since, as a sentence; empty while
    /// the stream plays.
    auto get_error() const -> const std::string&;

private:
    /// Opens a browser clip on the page's video element.
    auto open_element(std::shared_ptr<const video_clip> clip) -> bool;
    /// Sends the decoder @p batch's units and the clock's time, with @p flags (BGFX_VIDEO_DECODE_FRAME_*).
    void submit(const video_batch& batch, std::uint8_t flags);

    std::shared_ptr<const video_clip> clip_;
    video_playback playback_;
    gfx::texture::ptr texture_;
    /// The page's video element of a browser clip; null for the GPU's decoder.
    std::unique_ptr<video_element> element_;
    std::string error_;
};

/**
 * @brief Why a device with @p caps cannot play @p clip, as a sentence; empty when it can. The decoder checks the
 * stream's coded size and reference pictures itself when it is created.
 */
ENGINE_EXPORT auto get_video_decode_problem(const video_clip& clip, const gfx::device_caps& caps) -> std::string;

/// The format the decoder writes pictures in on a device with @p caps: RGBA8, else BGRA8; Unknown when neither.
ENGINE_EXPORT auto get_video_texture_format(const gfx::device_caps& caps) -> bgfx::TextureFormat::Enum;

/**
 * @brief The bytes the decoder may hold queued for @p clip before it drops pictures: twice the largest look-ahead of
 * the stream, and at least the largest batch a restart sends (a key picture to a look-ahead past the next one), at
 * least 16 MiB.
 */
ENGINE_EXPORT auto get_video_queue_bytes(const video_clip& clip) -> std::uint32_t;

/// The size of the decoder frame @ref write_video_decoder_frame writes for @p batch of @p clip.
ENGINE_EXPORT auto get_video_decoder_frame_size(const video_clip& clip, const video_batch& batch) -> std::uint32_t;

/**
 * @brief Writes the bgfx::VideoDecoderFrame of @p batch into @p destination (8-byte aligned, of
 * @ref get_video_decoder_frame_size bytes): the frame, its units' sizes and times, then their bytes, the frame's
 * pointers pointing into @p destination.
 * @param presentation_us The time to show; bgfx shows a picture only for a frame with no units.
 * @param flags BGFX_VIDEO_DECODE_FRAME_*.
 */
ENGINE_EXPORT void write_video_decoder_frame(std::uint8_t* destination,
                                             const video_clip& clip,
                                             const video_batch& batch,
                                             std::int64_t presentation_us,
                                             std::uint8_t flags);

} // namespace unravel
