#pragma once

#include <engine/video/video_clip.h>

#include <filesystem/filesystem.h>
#include <serialization/serialization.h>

#include <string>

namespace unravel
{
SERIALIZE_EXTERN(video_access_unit);
SERIALIZE_EXTERN(video_clip);

/// Writes a compiled Video Clip: its description and pictures' table, not its data (get_video_data_file). False when
/// the file could not be written.
auto save_to_file_bin(const std::string& absolute_path, const video_clip& obj) -> bool;
/// Reads a compiled Video Clip, which names the file its data lies in (get_video_data_file) and does not read it.
/// False when the file is missing or not a compiled clip.
auto load_from_file_bin(const std::string& absolute_path, video_clip& obj) -> bool;
/// The file the data of the compiled clip at @p compiled_path lies in: its name with ".video" added.
auto get_video_data_file(const std::string& compiled_path) -> std::string;
/// Whether @p file, in a compiled folder, is a clip's data file.
auto is_video_data_file(const fs::path& file) -> bool;
/**
 * @brief Reads a compiled Video Clip's description alone - codec, picture size, bit depth, chroma and duration - from
 * the file's first bytes: its parameter sets and units stay empty, unread. For a check that needs the facts and not
 * the pictures' table. False when the file is missing or not a compiled clip.
 */
auto load_description_from_file_bin(const std::string& absolute_path, video_clip& obj) -> bool;

} // namespace unravel
