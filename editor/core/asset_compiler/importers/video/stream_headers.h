#pragma once

#include <engine/video/video_clip.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace unravel
{
namespace importer
{

/**
 * @brief Reads the format of a stream's pictures into @p clip - its bit depth, chroma and coded size - from the
 *        headers its decoder starts from, with the parsers bgfx's decoders read them with (bgfx's 3rdparty/mini_video).
 *
 * The coded size is derived as bgfx derives it when it creates a decoder (getVideoStreamDesc in bgfx's src/video.h:
 * whole H.264 macroblocks, H.265's coded luma size, AV1's largest frame, the largest frame of VP9's first picture), so
 * a check of it before the decoder is made agrees with bgfx's. Unlike bgfx's peekVideoStreamDesc, a stream the GPU
 * decoders do not take (H.264 High 10, H.265 4:4:4) is read too: the browser's own decoder may play it, and the
 * device check and the project audit say why a GPU decoder does not.
 *
 * @param headers H.264 or H.265 parameter sets in Annex B (the first sequence parameter set counts), AV1 OBUs (the
 *        first sequence header counts), or VP9's first key frame, of the codec @p clip names.
 * @param size The headers' size in bytes.
 * @param clip Its codec says how to read the headers; receives the format.
 * @param error Receives why the headers were refused, as a lowercase clause ("the video track's H.264 sequence
 *        parameter set is damaged").
 * @return False when the headers hold no sequence header the parsers read whole, or one for pictures a Video Clip
 *         cannot describe (monochrome, 4:4:0).
 */
auto read_video_stream_format(const std::uint8_t* headers, std::size_t size, video_clip& clip, std::string& error)
    -> bool;

/// Copies the first sequence header OBU of @p size bytes of AV1 OBUs into @p out, its OBU header included; false when
/// none lies whole in them.
auto find_av1_sequence_header(const std::uint8_t* obus, std::size_t size, std::vector<std::uint8_t>& out) -> bool;

} // namespace importer
} // namespace unravel
