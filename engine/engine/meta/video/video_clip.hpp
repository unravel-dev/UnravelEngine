#pragma once

#include <engine/video/video_clip.h>

#include <serialization/serialization.h>

#include <string>

namespace unravel
{
SERIALIZE_EXTERN(video_access_unit);
SERIALIZE_EXTERN(video_clip);

/// Writes a compiled Video Clip. False when the file could not be written.
auto save_to_file_bin(const std::string& absolute_path, const video_clip& obj) -> bool;
/// Reads a compiled Video Clip. False when the file is missing or not a compiled clip.
auto load_from_file_bin(const std::string& absolute_path, video_clip& obj) -> bool;
/**
 * @brief Reads a compiled Video Clip's description alone - codec, picture size, bit depth, chroma and duration - from
 * the file's first bytes: its parameter sets, units and bitstream stay empty, unread. For a check that needs the
 * facts and not the video. False when the file is missing or not a compiled clip.
 */
auto load_description_from_file_bin(const std::string& absolute_path, video_clip& obj) -> bool;

} // namespace unravel
