#pragma once
#include <engine/engine_export.h>

#include <cstdint>
#include <string>
#include <vector>

namespace unravel
{

/// The codec of a Video Clip's pictures. The order matches bgfx::VideoCodec.
enum class video_codec : std::uint8_t
{
    h264,
    h265,
    av1,
    vp9,
};

/// How a picture's chroma is sampled, in the numbering bgfx::isVideoCodecValid takes.
enum class video_chroma : std::uint8_t
{
    yuv420 = 0,
    yuv422 = 2,
    yuv444 = 4,
};

/// One compressed picture of a clip (an AV1 temporal unit, a VP9 superframe), in decode order.
struct video_access_unit
{
    /// Where its bytes start in video_clip::bitstream.
    std::uint64_t offset{};
    /// Its size in bytes.
    std::uint32_t size{};
    /// When it shows, in microseconds from the first picture.
    std::int64_t pts_us{};
    /// Whether decoding can start here: an IDR picture or a key frame.
    bool is_key{};

    auto operator==(const video_access_unit& other) const -> bool = default;
};

/**
 * @brief An imported video: the pictures of one video track, compressed, ready for the GPU's decoder, or for a
 * browser the source file whole.
 *
 * The asset compiler reads the source container once; a game never parses one. H.264 and H.265 pictures are stored
 * as Annex B byte streams, AV1 and VP9 pictures as the container held them. A browser build's clip holds the source
 * file instead (container), which the page's video element plays, and no pictures.
 */
struct video_clip
{
    video_codec codec{video_codec::h264};
    /// The picture size in pixels.
    std::uint16_t width{};
    std::uint16_t height{};
    /// Bits per sample: 8, 10 or 12.
    std::uint8_t bit_depth{8};
    video_chroma chroma{video_chroma::yuv420};
    /// From the first picture's start to the last picture's end, in microseconds.
    std::int64_t duration_us{};
    /// What the decoder is created with: the Annex B parameter sets of H.264 and H.265, the sequence header OBU of
    /// AV1, the first key frame of VP9.
    std::vector<std::uint8_t> parameter_sets;
    /// The pictures in decode order.
    std::vector<video_access_unit> access_units;
    /// The pictures' bytes, back to back in decode order.
    std::vector<std::uint8_t> bitstream;
    /// A browser build's clip: the source file's bytes, which the page's video element plays. Empty in a clip for the
    /// GPU's decoder.
    std::vector<std::uint8_t> container;
};

/// Whether @p clip is a browser build's: the page's video element plays its source file, the GPU's decoder nothing.
ENGINE_EXPORT auto is_browser_video_clip(const video_clip& clip) -> bool;

/// The codec's name as a user reads it: "H.264", "H.265", "AV1", "VP9".
ENGINE_EXPORT auto get_video_codec_name(video_codec codec) -> const char*;

/// The chroma sampling as a user reads it: "4:2:0", "4:2:2", "4:4:4".
ENGINE_EXPORT auto get_video_chroma_name(video_chroma chroma) -> const char*;

/// The clip's duration in seconds.
ENGINE_EXPORT auto get_video_duration_seconds(const video_clip& clip) -> double;

/// Pictures per second over the whole clip; 0 for a clip with no duration.
ENGINE_EXPORT auto get_video_frame_rate(const video_clip& clip) -> double;

/**
 * @brief Why @p clip's data cannot play, as a sentence; empty when it can: its codec is known, and it holds a source
 * file for the browser, or pictures that each lie in the bitstream, back to back in decode order.
 */
ENGINE_EXPORT auto get_video_clip_problem(const video_clip& clip) -> std::string;

} // namespace unravel
