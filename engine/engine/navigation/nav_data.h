#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_settings.h>
#include <engine/navigation/nav_tile_graph.h>

#include <filesystem/filesystem.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct dtMeshHeader;

namespace unravel
{
class nav_world;

/// One baked tile as a .nav file keeps it.
struct nav_data_tile
{
    int32_t x = 0;
    int32_t z = 0;
    int32_t layer = 0;
    /// What the tile was built from (hash_nav_tile_input): a tile whose input hashes alike needs no rebuild.
    uint64_t source_hash = 0;
    /// The Detour tile as dtCreateNavMeshData made it: no pointers, so it loads on 64-bit and 32-bit players alike.
    std::vector<uint8_t> data;
    /// The compressed voxel cache (make_nav_voxel_cache), for volumes whose tiles rebuild in play; empty otherwise.
    std::vector<uint8_t> voxel_cache;
    /// The tile's graph (make_nav_tile_graph), for searches between tiles far apart; null for an empty tile.
    std::shared_ptr<const nav_tile_graph> graph;
};

/// The tiles of one agent type, with what they were built for.
struct nav_data_agent_type
{
    std::string name;
    /// hash_nav_build_config of the config the tiles were built with.
    uint64_t config_hash = 0;
    std::vector<nav_data_tile> tiles;
};

/**
 * @struct nav_data
 * @brief A volume's baked navigation, as its .nav file in the compiled cache holds it: derived data, keyed by content,
 * never saved in a data folder.
 */
struct nav_data
{
    /// The version of the file's layout and of what a build writes: a file of another version is built again.
    static constexpr uint32_t FORMAT_VERSION = 3;

    /// The content hash of what the tiles were built from (nav_volume_plan::key), which names the file.
    uint64_t key = 0;
    /// The Detour data version the tiles were made with: another one is built again.
    int32_t detour_version = 0;
    float tile_size = NAV_DEFAULT_TILE_SIZE;
    std::vector<nav_data_agent_type> agent_types;

    /// Whether the tiles fit this build's Detour.
    auto is_current() const -> bool;
};

/// The Detour data version of this build: what nav_data::detour_version holds for tiles built now.
ENGINE_EXPORT auto get_nav_detour_version() -> int32_t;

/// The file the bake of @p key is kept in: app:/compiled/.navmesh/<key>.nav, a folder no data folder compiles into.
ENGINE_EXPORT auto get_nav_bake_path(uint64_t key) -> fs::path;

/// Writes @p data to @p path, whole or not at all. Logs a sentence and returns false when it could not.
ENGINE_EXPORT auto save_nav_data(const fs::path& path, const nav_data& data) -> bool;

/// The data in @p path; null when there is none, or it is damaged or of another version.
ENGINE_EXPORT auto load_nav_data(const fs::path& path) -> std::shared_ptr<nav_data>;

/// The bytes save_nav_data writes for @p data, and the data those bytes hold: for checks of the format.
ENGINE_EXPORT auto write_nav_data_bytes(const nav_data& data) -> std::vector<uint8_t>;

/// The data @p bytes hold, as load_nav_data reads a file: null when they are damaged or of another version.
ENGINE_EXPORT auto read_nav_data_bytes(const std::vector<uint8_t>& bytes) -> std::shared_ptr<nav_data>;

/// Reads the Detour header at the start of the tile @p data into @p header; false when the data is too short for one or
/// is not a Detour tile. The header's version is the caller's to check.
ENGINE_EXPORT auto read_nav_tile_header(const std::vector<uint8_t>& data, dtMeshHeader& header) -> bool;

/// How many polygons the Detour tile @p data holds; 0 for empty or damaged data.
ENGINE_EXPORT auto get_nav_tile_polygon_count(const std::vector<uint8_t>& data) -> uint32_t;

/**
 * @brief Whether the Detour tile @p data is whole: a header of this build's Detour version whose parts, laid out as
 * Detour's addTile reads them, fill the data exactly. Detour reads a tile's parts in place without checking its size,
 * so a tile that is not whole never reaches it: a .nav file holding one reads as damaged.
 */
ENGINE_EXPORT auto is_nav_tile_whole(const std::vector<uint8_t>& data) -> bool;

/**
 * @brief Sets every tile of @p data in @p world for @p owner: each agent type's tiles go to the world's agent type of
 * the same name, when they were built with that type's config. @p config_hashes holds hash_nav_build_config of each of
 * the world's agent types, by index. Agent types the world does not have, or built with another config, are left out.
 * Returns how many tiles went in.
 */
ENGINE_EXPORT auto add_nav_data_to_world(const nav_data& data,
                                         nav_world& world,
                                         uint64_t owner,
                                         const std::vector<uint64_t>& config_hashes) -> size_t;

} // namespace unravel
