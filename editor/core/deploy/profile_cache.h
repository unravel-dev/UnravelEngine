#pragma once

#include "result.h"

#include <filesystem/filesystem.h>

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

/// The profiles' cache in the project, cache/profiles/<profile>/: the cooked texture variants in <protocol>/,
/// laid out as the protocol's compiled folder, one file per asset and profile; the cooked shaders in
/// shaders/<protocol>/; the audio variants in audio/<protocol>/; the video variants in video/<protocol>/; the foliage
/// variants in foliage/<protocol>/; the destructible variants in destructibles/<protocol>/; the last deploy's debug
/// files in symbols/; a web profile's data as the game reads it in web/, which the build's site holds cut into chunks.
/// Derived data: any of it can be deleted and is made again by the next deploy that needs it.
namespace unravel::deployment
{

/// The project's folder of derived data beside the compiled cache.
constexpr const char* CACHE_FOLDER = "cache";

/// cache/profiles/<profile> in the project.
auto get_profile_cache_folder(const fs::path& project_root, const std::string& profile) -> fs::path;

/// The folder of a profile's variants of a protocol's compiled files: cache/profiles/<profile>/<protocol>.
auto get_profile_variants_folder(const fs::path& project_root, const std::string& profile, const std::string& protocol) -> fs::path;

/// The folder of a web profile's second texture set of a protocol, compressed for the set `set` (one of
/// ex::TEXTURE_SET_NAMES): cache/profiles/<profile>/textures_<set>/<protocol>.
auto get_profile_texture_set_folder(const fs::path& project_root,
                                    const std::string& profile,
                                    const std::string& set,
                                    const std::string& protocol) -> fs::path;

/// The folder of a profile's cooked shaders of a protocol: cache/profiles/<profile>/shaders/<protocol>.
auto get_profile_shaders_folder(const fs::path& project_root, const std::string& profile, const std::string& protocol) -> fs::path;

/// The folder of a profile's audio variants of a protocol, laid out as its compiled folder:
/// cache/profiles/<profile>/audio/<protocol>.
auto get_profile_audio_folder(const fs::path& project_root, const std::string& profile, const std::string& protocol) -> fs::path;

/// The folder of a profile's Video Clip variants of a protocol, laid out as its compiled folder:
/// cache/profiles/<profile>/video/<protocol>.
auto get_profile_video_folder(const fs::path& project_root, const std::string& profile, const std::string& protocol) -> fs::path;

/// The folder of a profile's foliage variants of a protocol, laid out as its compiled folder:
/// cache/profiles/<profile>/foliage/<protocol>.
auto get_profile_foliage_folder(const fs::path& project_root, const std::string& profile, const std::string& protocol) -> fs::path;

/// The folder of a profile's destructible variants of a protocol, laid out as its compiled folder:
/// cache/profiles/<profile>/destructibles/<protocol>.
auto get_profile_destructible_folder(const fs::path& project_root, const std::string& profile, const std::string& protocol)
    -> fs::path;

/// The debug files of the profile's last deploy: its executable and the player's symbols, which a kept
/// release takes along (cache/profiles/<profile>/symbols).
auto get_profile_symbols_folder(const fs::path& project_root, const std::string& profile) -> fs::path;

/// The folder a web profile's deploy writes the game's data into, data/<protocol>/ as the game reads it: the site
/// in the deploy folder holds it as chunks, and the next deploy takes the unchanged entries of the packs kept here
/// (cache/profiles/<profile>/web).
auto get_profile_web_data_folder(const fs::path& project_root, const std::string& profile) -> fs::path;

/// What a sweep did: how many files it deleted, and the ones it could not delete.
struct sweep_report
{
    std::size_t removed{};
    std::vector<fs::path> failed;
};

/**
 * @brief Deletes every file under `folder` that `kept` does not name, and the folders left empty.
 * @param kept Paths relative to `folder` as fs::make_path_key makes them of generic strings.
 */
auto sweep_folder(const fs::path& folder, const std::unordered_set<std::string>& kept) -> sweep_report;

/// Deletes a profile's cache folder.
auto remove_profile_cache(const fs::path& project_root, const std::string& profile) -> result;

/// Moves a profile's cache folder to the profile's new name; nothing to move is no failure.
auto rename_profile_cache(const fs::path& project_root, const std::string& profile, const std::string& new_name) -> result;

/// Deletes the cache folders of profiles the project no longer has (deleted outside the editor, say).
/// @return The names of the folders deleted.
auto remove_unknown_profile_caches(const fs::path& project_root, const std::vector<std::string>& profiles) -> std::vector<std::string>;

} // namespace unravel::deployment
