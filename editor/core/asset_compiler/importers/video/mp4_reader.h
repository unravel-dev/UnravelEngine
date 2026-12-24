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
 * @brief Reads the first video track of an ISO base media file (.mp4, .m4v, .mov) into a Video Clip.
 *
 * Takes H.264, H.265, AV1 and VP9 tracks, in sample tables or in movie fragments. H.264 and H.265 pictures become
 * Annex B byte streams; the parameter sets come from the track's configuration, or from its first picture when the
 * track carries them in band. The bit depth, chroma, coded size and references come from the stream's own headers
 * (read_video_stream_format), not from the container. Of a track its edit list trims, the clip takes the part shown.
 * Times are moved so the first picture shows at 0.
 *
 * @param data The whole file.
 * @param size Its size in bytes.
 * @param clip Receives the track: its description and the table of its pictures.
 * @param pictures Receives the pictures' bytes back to back in decode order, where the table's offsets point: the
 *        clip's data file.
 * @param error Receives why the file was refused, as a lowercase clause ("the file holds no video track").
 * @return False when the file is not an ISO base media file or holds no video track of those codecs, when the track
 *         keeps its pictures in another file or its edit list repeats, retimes or hides all of them, or when its headers
 *         are damaged or describe pictures a Video Clip cannot hold (read_video_stream_format).
 */
auto read_mp4_video(const std::uint8_t* data,
                    std::size_t size,
                    video_clip& clip,
                    std::vector<std::uint8_t>& pictures,
                    std::string& error) -> bool;

/**
 * @brief Reads what read_mp4_video does but the pictures: the clip's codec, size, configuration and duration, with
 *        the same checks of the file. Leaves the clip's access units empty.
 */
auto read_mp4_video_description(const std::uint8_t* data, std::size_t size, video_clip& clip, std::string& error)
    -> bool;

} // namespace importer
} // namespace unravel
