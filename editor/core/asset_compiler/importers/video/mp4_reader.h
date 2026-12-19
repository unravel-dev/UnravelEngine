#pragma once

#include <engine/video/video_clip.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace unravel
{
namespace importer
{

/**
 * @brief Reads the first video track of an ISO base media file (.mp4, .m4v, .mov) into a Video Clip.
 *
 * Takes H.264, H.265, AV1 and VP9 tracks, in sample tables or in movie fragments. H.264 and H.265 pictures become
 * Annex B byte streams; the parameter sets come from the track's configuration, or from its first picture when the
 * track carries them in band. Times are moved so the first picture shows at 0.
 *
 * @param data The whole file.
 * @param size Its size in bytes.
 * @param clip Receives the track.
 * @param error Receives why the file was refused, as a lowercase clause ("the file holds no video track").
 * @return False when the file is not an ISO base media file or holds no video track of those codecs, or when the track
 *         keeps its pictures in another file or is trimmed by an edit list.
 */
auto read_mp4_video(const std::uint8_t* data, std::size_t size, video_clip& clip, std::string& error) -> bool;

/**
 * @brief Reads what read_mp4_video does but the pictures: the clip's codec, size, configuration and duration, with
 *        the same checks of the file. Leaves the clip's access units and bitstream empty.
 */
auto read_mp4_video_description(const std::uint8_t* data, std::size_t size, video_clip& clip, std::string& error)
    -> bool;

} // namespace importer
} // namespace unravel
