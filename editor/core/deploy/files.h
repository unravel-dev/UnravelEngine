#pragma once

#include <engine/assets/asset_storage.h>
#include <filesystem/filesystem.h>
#include <filesystem/mirror.h>
#include <filesystem/pack.h>

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

/// Which files a deploy ships, and the copy and pack steps that move them. Every step throws on failure,
/// so the deploy reports a failed step instead of a partial build that looks finished.
namespace unravel::deployment
{

/// The asset index's name in builds of older engine versions: a folder holding it is an earlier deploy,
/// and a deploy removes it (the index is ex::get_asset_index_file_name()).
constexpr const char* LEGACY_ASSET_INDEX_NAME = "assets.pack";
/// The folder of a deployed build that holds one folder per protocol.
constexpr const char* DATA_FOLDER = "data";

/// Whether a file or folder is at `path`; one that cannot be checked counts as missing.
auto is_present(const fs::path& path) -> bool;

/// Where the compiled file of the asset at `key` lies in its protocol's compiled folder ("app:/data/a/b.png"
/// -> "a/b.png.asset"); empty for keys outside the protocol's data folder.
auto get_compiled_relative_path(const std::string& key) -> fs::path;

/**
 * @brief The compiled files a deployed game reads for the asset at `key`, in the protocol whose folder
 * is `protocol_root`: one per renderer for a shader, a Video Clip's file and its data file; none for code and for
 * keys outside the protocol's data folder (the embedded primitives).
 *
 * @param shader_variants The renderer extensions of the target (".spirv"); empty: every renderer this
 * platform compiles shaders for.
 */
auto get_compiled_paths(const std::string& key, const fs::path& protocol_root, const std::set<std::string>& shader_variants = {})
    -> std::vector<fs::path>;

/// Whether `file` is a compiled shader for a renderer outside `shader_variants`; never when that is empty.
auto is_other_shader_variant(const fs::path& file, const std::set<std::string>& shader_variants) -> bool;

/// The asset key ("app:/data/a/b.png") of a file in a protocol's compiled folder, from its path relative
/// to that folder ("a/b.png.asset").
auto get_source_key(const std::string& protocol, const fs::path& compiled_relative) -> std::string;

/// A file a script library build leaves beside its dll for debugging: symbols (.pdb, .mdb) or docs (an
/// .xml named like a dll next to it).
auto is_debug_companion_file(const fs::path& file) -> bool;
/// Files a pack does not take: script libraries, the .NET and native libraries they use, and their companions, which the
/// runtime loads by path.
auto is_loose_only_file(const fs::path& file) -> bool;
/// Whether a deploy ships a file of the compiled cache: not compiled code assets (the script library and the libraries
/// beside it ship instead), not the library of the project's editor scripts, its companions or the libraries it uses, not the compiler's manifests and
/// temporary files, not the editor's path tracer files, debug companions only when asked for.
auto is_shipped_compiled_file(const fs::path& file, bool with_debug_symbols) -> bool;

/// Decides whether a deploy ships a compiled file, given the file and its path relative to the protocol's
/// compiled folder (which names the asset it was compiled from).
using compiled_file_filter = std::function<bool(const fs::path& file, const fs::path& relative)>;

/// Folders of cooked variants laid over a protocol's compiled cache, each holding files at the paths their
/// compiled files have. A variant in an earlier folder wins over one in a later folder. A cooked file without a
/// compiled file, such as a shader for a renderer the editor does not compile for itself, ships as well.
using cooked_folders = std::vector<fs::path>;

/// The file that ships for the compiled file at `relative`: the variant in the first cooked folder that has
/// one, otherwise `compiled_file`.
auto get_shipped_variant(const cooked_folders& cooked, const fs::path& relative, const fs::path& compiled_file) -> fs::path;

/**
 * @brief The files a protocol's pack holds, read straight from the compiled cache: the compiled files
 * `is_shipped` keeps, with their cooked variants in their place, the cooked files it keeps that have no
 * compiled file, and the asset index. In name order, so the same build packs to the same bytes. A Video Clip's data
 * is stored raw (pack_input::is_stored_raw).
 */
auto collect_pack_inputs(const fs::path& compiled,
                         const cooked_folders& cooked,
                         const fs::path& index,
                         const compiled_file_filter& is_shipped) -> std::vector<fs::pack_input>;

/// fs::mirror_directory that throws on failure.
void mirror_or_throw(const fs::path& from,
                     const fs::path& to,
                     const fs::mirror_filter& include = {},
                     const fs::mirror_source& source_of = {});
/// fs::copy_file_if_changed that throws on failure.
void copy_file_or_throw(const fs::path& from, const fs::path& to);
/// Writes the `size` bytes at `data` to `file`, replacing it; whether all of them reached the file, which only
/// closing the file shows (a full disk fails the final flush).
auto write_file(const fs::path& file, const void* data, std::size_t size) -> bool;
/// Writes `text` to `file` byte for byte, replacing it; throws when any of it did not reach the file.
void write_text_or_throw(const fs::path& file, const std::string& text);
/// Removes `file`; a missing one is fine. Throws when it stays (a file another program holds open), for files
/// whose staying changes what the game loads: an older pack would be mounted over the new files.
void remove_file_or_throw(const fs::path& file);

/// The key=value lines of a stamp the build left beside what it made; empty for a missing file.
auto read_stamp(const fs::path& file) -> std::map<std::string, std::string>;

/// How a player's version problem names the player and what mends it.
struct player_wording
{
    /// The player as a sentence starts with it: "The Android player beside this editor".
    const char* player;
    /// What mends it, as a sentence: "Rebuild the editor."
    const char* advice;
};

/**
 * @brief Why a player whose stamp gives `player_version` (its engine_version) cannot ship from an editor of
 * `engine_version`, in one sentence, or empty. A player of another build may not read the data this editor deploys.
 */
auto get_version_problem(const std::string& player_version, const std::string& engine_version, const player_wording& wording)
    -> std::string;
/// get_version_problem for the desktop player at `player`, from the stamp beside it.
auto get_player_version_problem(const fs::path& player, const std::string& engine_version) -> std::string;
/// Overlays the cooked variants the filter keeps onto loose compiled files in `destination`; an earlier
/// folder's variant wins.
void copy_cooked_or_throw(const cooked_folders& cooked, const fs::path& destination, const compiled_file_filter& is_shipped);

/// Writes the entries `include` keeps (by location) as an asset index.
void write_asset_index(const asset_database::database_t& database,
                       const fs::path& file,
                       const std::function<bool(const std::string& location)>& include);

/// Whether a file at the top of a deployed build is an executable or a library of this platform.
auto is_binary_file(const fs::path& file) -> bool;
/// The name a shipped binary is matched by; names compare as the file system does.
auto get_binary_key(const fs::path& file) -> std::string;
/// Removes the executables and libraries at the top of `deploy_root` this build no longer ships. `shipped`
/// holds get_binary_key names.
void remove_stale_binaries(const fs::path& deploy_root, const std::set<std::string>& shipped);
/// Decides by its name whether an entry of a folder stays when the folder is pruned.
using kept_entry_filter = std::function<bool(const fs::path& name)>;
/// Removes every entry of `folder` that `is_kept` refuses; a missing folder holds none. Throws when the folder
/// cannot be listed or an entry cannot be removed (a file another program holds open), so nothing a build no
/// longer ships stays behind unnoticed.
void prune_folder_or_throw(const fs::path& folder, const kept_entry_filter& is_kept);
/// Removes everything next to `kept` in its folder: an older runtime version beside the current one.
void remove_siblings(const fs::path& kept);

} // namespace unravel::deployment
