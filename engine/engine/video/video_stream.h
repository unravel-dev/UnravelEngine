#pragma once
#include <engine/engine_export.h>

#include <engine/video/video_clip.h>
#include <engine/video/video_element.h>
#include <engine/video/video_playback.h>

#include <filesystem/pack.h>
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

    /// The texture the decoder writes; null while closed. It is transparent black until the first picture.
    auto get_texture() const -> const gfx::texture::ptr&;

    /**
     * @brief The number of the texture's picture: a new one, from a count all streams share, in each update that may
     * have put another picture in (as video_picture_watch tells for the GPU's decoder, or when the page's element
     * copied one). A copy that took this number holds the texture's picture. Zero while closed and until the first
     * new picture, while the texture is transparent black.
     */
    auto get_picture_version() const -> std::uint64_t;

    /// Why the last open failed, or why a page's video element stopped the stream since, as a sentence; empty while
    /// the stream plays.
    auto get_error() const -> const std::string&;

private:
    /// Opens a browser clip on the page's video element.
    auto open_element(std::shared_ptr<const video_clip> clip) -> bool;
    /**
     * @brief Sends the decoder @p batch's units and the clock's time, with @p flags (BGFX_VIDEO_DECODE_FRAME_*).
     * @return False when the units' bytes could not be read: the stream closes and keeps the reason.
     */
    auto submit(const video_batch& batch, std::uint8_t flags) -> bool;
    /// Gives the texture's picture a new number.
    void note_new_picture();

    std::shared_ptr<const video_clip> clip_;
    /// The clip's data file, which the decoder's units are read from as they play.
    fs::readable_file data_;
    video_playback playback_;
    /// Which updates may change the decoder's picture.
    video_picture_watch picture_watch_;
    gfx::texture::ptr texture_;
    /// The page's video element of a browser clip; null for the GPU's decoder.
    std::unique_ptr<video_element> element_;
    std::string error_;
    /// The number of the texture's picture (get_picture_version).
    std::uint64_t picture_version_{};
};

/**
 * @brief Opens the data file of the loaded @p clip into @p data: a mounted pack's entry where one holds it, else the
 * file on disk.
 * @return False when the file is missing or holds other than the clip's pictures; @p error says why, as a sentence.
 */
ENGINE_EXPORT auto open_video_data(const video_clip& clip, fs::readable_file& data, std::string& error) -> bool;

/**
 * @brief Why a device with @p caps cannot play @p clip, as a sentence; empty when it can. The decoder checks the rest
 * of the stream's headers, its profile and coding tools, when it is created.
 */
ENGINE_EXPORT auto get_video_decode_problem(const video_clip& clip, const gfx::device_caps& caps) -> std::string;

/**
 * @brief Whether the GPU's video decoder takes a @p codec stream of @p bit_depth and @p chroma on some device: the
 * formats bgfx's decoders take on every graphics API (getDecodableCodecCaps in bgfx's src/video.h), 4:2:0 only, H.264
 * at 8 bits and the other codecs at 8 or 10. A device may take less (gfx::device_caps::can_decode_video).
 */
ENGINE_EXPORT auto is_gpu_decodable_video_format(video_codec codec, std::uint32_t bit_depth, video_chroma chroma)
    -> bool;

/// The format the decoder writes pictures in on a device with @p caps: RGBA8, else BGRA8; Unknown when neither.
ENGINE_EXPORT auto get_video_texture_format(const gfx::device_caps& caps) -> bgfx::TextureFormat::Enum;

/**
 * @brief The bytes the decoder may hold queued for @p clip before it drops pictures: twice the largest look-ahead of
 * the stream, and at least the largest batch a restart sends (a key picture to a look-ahead past the next one), at
 * least 16 MiB.
 */
ENGINE_EXPORT auto get_video_queue_bytes(const video_clip& clip) -> std::uint32_t;

/// The size of the decoder init @ref write_video_decoder_init writes for @p clip, which has pictures.
ENGINE_EXPORT auto get_video_decoder_init_size(const video_clip& clip) -> std::uint32_t;

/**
 * @brief Writes what @p clip's decoder is created with into @p destination (8-byte aligned, of
 * @ref get_video_decoder_init_size bytes): the bgfx::VideoDecoderInit, then the headers the decoder starts from, which
 * are the clip's parameter sets or, for VP9, its first picture read from @p data. The init's pointer points into
 * @p destination.
 * @return False when @p data does not hold that picture.
 */
ENGINE_EXPORT auto write_video_decoder_init(std::uint8_t* destination,
                                            const video_clip& clip,
                                            const fs::readable_file& data) -> bool;

/// The size of the decoder frame @ref write_video_decoder_frame writes for @p batch of @p clip.
ENGINE_EXPORT auto get_video_decoder_frame_size(const video_clip& clip, const video_batch& batch) -> std::uint32_t;

/**
 * @brief Writes the bgfx::VideoDecoderFrame of @p batch into @p destination (8-byte aligned, of
 * @ref get_video_decoder_frame_size bytes): the frame, its units' sizes and times, then their bytes read from
 * @p data, the frame's pointers pointing into @p destination.
 * @param presentation_us The time to show; bgfx shows a picture only for a frame with no units.
 * @param flags BGFX_VIDEO_DECODE_FRAME_*.
 * @return False when @p data does not hold the units' bytes: the frame written then has no units.
 */
ENGINE_EXPORT auto write_video_decoder_frame(std::uint8_t* destination,
                                             const video_clip& clip,
                                             const fs::readable_file& data,
                                             const video_batch& batch,
                                             std::int64_t presentation_us,
                                             std::uint8_t flags) -> bool;

} // namespace unravel
