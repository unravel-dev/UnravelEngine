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
    /// Where its bytes start in the clip's data.
    std::uint64_t offset{};
    /// Its size in bytes.
    std::uint32_t size{};
    /// When it shows, in microseconds from the clip's start. A picture the decoder needs but the clip does not show
    /// (the key picture before a cut clip's start) is timed before 0 or after the clip's end, which the clock never
    /// reaches.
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
 * as Annex B byte streams, AV1 and VP9 pictures as the container held them. A browser build's clip has the source
 * file instead, which the page's video element plays, and no pictures.
 *
 * The compiled clip holds the description and the table of pictures; its data, the pictures' bytes back to back in
 * decode order or the source file, lies in a file of its own beside it (get_video_data_file), which a loaded clip
 * names and a stream reads as it plays (open_video_data).
 */
struct video_clip
{
    video_codec codec{video_codec::h264};
    /// The picture size in pixels.
    std::uint16_t width{};
    std::uint16_t height{};
    /// Bits per sample: 8, 10 or 12, as the stream's own headers give it.
    std::uint8_t bit_depth{8};
    /// The chroma sampling, as the stream's own headers give it.
    video_chroma chroma{video_chroma::yuv420};
    /// From the first picture's start to the last picture's end, in microseconds.
    std::int64_t duration_us{};
    /// The size the decoder codes pictures at, the picture size rounded up to the codec's blocks, from the stream's
    /// own headers; what a device's decoder and largest texture must take.
    std::uint16_t coded_width{};
    std::uint16_t coded_height{};
    /// What the decoder is created with: the Annex B parameter sets of H.264 and H.265, the sequence header OBU of
    /// AV1. Empty for VP9, whose decoder starts from the clip's first picture, a key frame.
    std::vector<std::uint8_t> parameter_sets;
    /// The pictures in decode order.
    std::vector<video_access_unit> access_units;
    /// A browser build's clip: its data is the source file whole, which the page's video element plays, and it has no
    /// pictures or parameter sets.
    bool holds_source_file{};
    /// The file a loaded clip's data lies in, beside its compiled file; empty in a clip the importer just read.
    std::string data_file;
};

/// Whether @p clip is a browser build's: the page's video element plays its source file, the GPU's decoder nothing.
ENGINE_EXPORT auto is_browser_video_clip(const video_clip& clip) -> bool;

/// The codec's name as a user reads it: "H.264", "H.265", "AV1", "VP9".
ENGINE_EXPORT auto get_video_codec_name(video_codec codec) -> const char*;

/// Whether the decoder of @p codec is created with parameter sets: every codec's but VP9's, which starts from the
/// clip's first picture.
ENGINE_EXPORT auto has_video_parameter_sets(video_codec codec) -> bool;

/// The chroma sampling as a user reads it: "4:2:0", "4:2:2", "4:4:4".
ENGINE_EXPORT auto get_video_chroma_name(video_chroma chroma) -> const char*;

/// The clip's duration in seconds.
ENGINE_EXPORT auto get_video_duration_seconds(const video_clip& clip) -> double;

/**
 * @brief How many pictures @p clip shows: its units timed from 0 to its end. A clip cut from a longer track also
 * holds pictures its decoder needs, timed before 0 or after the end.
 */
ENGINE_EXPORT auto get_video_frame_count(const video_clip& clip) -> std::size_t;

/// Pictures shown per second over the whole clip; 0 for a clip with no duration.
ENGINE_EXPORT auto get_video_frame_rate(const video_clip& clip) -> double;

/// The bytes of @p clip's pictures: where the last one ends in its data. 0 for a browser build's clip.
ENGINE_EXPORT auto get_video_picture_bytes(const video_clip& clip) -> std::uint64_t;

/**
 * @brief Why @p clip cannot play, as a sentence; empty when it can: its codec is known, and it plays a source file in
 * the browser, or has the parameter sets its codec needs and pictures that lie back to back in decode order. Its data
 * file is checked when a stream opens it.
 */
ENGINE_EXPORT auto get_video_clip_problem(const video_clip& clip) -> std::string;

} // namespace unravel
