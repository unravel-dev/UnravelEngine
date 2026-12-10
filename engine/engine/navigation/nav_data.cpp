#include "nav_data.h"

#include <engine/assets/impl/asset_writer.h>
#include <engine/meta/navigation/nav_data.hpp>
#include <engine/navigation/nav_world.h>

#include <filesystem/pack.h>
#include <logging/logging.h>
#include <serialization/binary_archive.h>

#include <DetourNavMesh.h>

#include <algorithm>
#include <cinttypes>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <sstream>

// A .nav file holds Detour tiles as dtCreateNavMeshData writes them, and every player reads them in place: the
// browser's 32-bit build, Android arm64 and the 64-bit desktops. The parts are made of fixed-width fields only, so they
// have these sizes everywhere; a Detour or build option that changes one breaks the files of every other player.
static_assert(sizeof(dtMeshHeader) == 100, "A Detour tile header has the size every player reads it with.");
static_assert(sizeof(dtPoly) == 32, "A Detour polygon has the size every player reads it with.");
static_assert(sizeof(dtLink) == 16, "A Detour link (64-bit polygon references) has the size every player reads it with.");
static_assert(sizeof(dtPolyDetail) == 12, "A Detour detail mesh has the size every player reads it with.");
static_assert(sizeof(dtBVNode) == 16, "A Detour tree node has the size every player reads it with.");
static_assert(sizeof(dtOffMeshConnection) == 36, "A Detour link between points has the size every player reads it with.");

namespace unravel
{

auto nav_data::is_current() const -> bool
{
    return detour_version == DT_NAVMESH_VERSION;
}

auto get_nav_detour_version() -> int32_t
{
    return DT_NAVMESH_VERSION;
}

auto get_nav_bake_path(uint64_t key) -> fs::path
{
    char name[32] = {};
    std::snprintf(name, sizeof(name), "%016" PRIx64 ".nav", key);
    return fs::path("app:/compiled/.navmesh") / name;
}

namespace
{
/// @p bytes rounded up to Detour's four-byte steps.
auto align_nav_tile_part(int64_t bytes) -> int64_t
{
    return (bytes + 3) & ~int64_t(3);
}

/// The bytes a tile of @p header takes, its parts laid out as Detour's addTile reads them; -1 for a header with a
/// count below zero.
auto get_nav_tile_bytes(const dtMeshHeader& header) -> int64_t
{
    const int64_t counts[] = {header.vertCount,
                              header.polyCount,
                              header.maxLinkCount,
                              header.detailMeshCount,
                              header.detailVertCount,
                              header.detailTriCount,
                              header.bvNodeCount,
                              header.offMeshConCount};
    if(std::any_of(std::begin(counts),
                   std::end(counts),
                   [](int64_t count)
                   {
                       return count < 0;
                   }))
    {
        return -1;
    }
    return align_nav_tile_part(int64_t(sizeof(dtMeshHeader))) +
           align_nav_tile_part(int64_t(sizeof(float)) * 3 * header.vertCount) +
           align_nav_tile_part(int64_t(sizeof(dtPoly)) * header.polyCount) +
           align_nav_tile_part(int64_t(sizeof(dtLink)) * header.maxLinkCount) +
           align_nav_tile_part(int64_t(sizeof(dtPolyDetail)) * header.detailMeshCount) +
           align_nav_tile_part(int64_t(sizeof(float)) * 3 * header.detailVertCount) +
           align_nav_tile_part(int64_t(4) * header.detailTriCount) +
           align_nav_tile_part(int64_t(sizeof(dtBVNode)) * header.bvNodeCount) +
           align_nav_tile_part(int64_t(sizeof(dtOffMeshConnection)) * header.offMeshConCount);
}

/// Whether every tile of @p data is whole (is_nav_tile_whole); an empty tile counts as whole.
auto are_nav_tiles_whole(const nav_data& data) -> bool
{
    for(const auto& agent : data.agent_types)
    {
        for(const auto& tile : agent.tiles)
        {
            if(!tile.data.empty() && !is_nav_tile_whole(tile.data))
            {
                return false;
            }
        }
    }
    return true;
}

template<typename Stream>
auto write_nav_data_stream(Stream& stream, const nav_data& data) -> bool
{
    return serialization::write_binary(stream,
                                       [&](ser20::oarchive_binary_t& ar)
                                       {
                                           const uint32_t version = nav_data::FORMAT_VERSION;
                                           return try_save(ar, ser20::make_nvp("version", version)) &&
                                                  try_save(ar, ser20::make_nvp("navigation", data));
                                       });
}

auto read_nav_data_buffer(const void* bytes, size_t size) -> std::shared_ptr<nav_data>
{
    auto data = std::make_shared<nav_data>();
    uint32_t version = 0;
    const bool loaded = serialization::read_binary(bytes,
                                                   size,
                                                   [&](ser20::iarchive_binary_t& ar)
                                                   {
                                                       try_load(ar, ser20::make_nvp("version", version));
                                                       if(version != nav_data::FORMAT_VERSION)
                                                       {
                                                           return false;
                                                       }
                                                       return try_load(ar, ser20::make_nvp("navigation", *data));
                                                   });
    if(!loaded || !data->is_current() || !are_nav_tiles_whole(*data))
    {
        return nullptr;
    }
    return data;
}
} // namespace

auto save_nav_data(const fs::path& path, const nav_data& data) -> bool
{
    fs::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    bool saved = false;
    asset_writer::atomic_write_file(
        path,
        [&](const fs::path& temp)
        {
            std::ofstream stream(temp, std::ios::binary);
            saved = write_nav_data_stream(stream, data);
        },
        ec);
    if(ec || !saved)
    {
        APPLOG_ERROR("The navigation data {0} could not be written.", path.generic_string());
        return false;
    }
    return true;
}

auto load_nav_data(const fs::path& path) -> std::shared_ptr<nav_data>
{
    const auto file = fs::read_readable_file(path);
    if(!file.is_found())
    {
        return nullptr;
    }
    auto data = read_nav_data_buffer(file.data, file.size);
    if(!data)
    {
        APPLOG_WARNING("The navigation file {0} is damaged or of another version, so its volume has no mesh from it.",
                       path.generic_string());
    }
    return data;
}

auto write_nav_data_bytes(const nav_data& data) -> std::vector<uint8_t>
{
    std::ostringstream stream(std::ios::binary);
    if(!write_nav_data_stream(stream, data))
    {
        return {};
    }
    const std::string text = stream.str();
    return {text.begin(), text.end()};
}

auto read_nav_data_bytes(const std::vector<uint8_t>& bytes) -> std::shared_ptr<nav_data>
{
    return read_nav_data_buffer(bytes.data(), bytes.size());
}

auto add_nav_data_to_world(const nav_data& data,
                           nav_world& world,
                           uint64_t owner,
                           const std::vector<uint64_t>& config_hashes) -> size_t
{
    if(!data.is_current() || data.tile_size != world.get_tile_size())
    {
        return 0;
    }
    size_t added = 0;
    const auto& agent_types = world.get_agent_types();
    for(const auto& agent : data.agent_types)
    {
        const auto found = std::find_if(agent_types.begin(),
                                        agent_types.end(),
                                        [&](const nav_agent_type& type)
                                        {
                                            return type.name == agent.name;
                                        });
        if(found == agent_types.end())
        {
            continue;
        }
        const auto index = uint32_t(found - agent_types.begin());
        if(index >= config_hashes.size() || config_hashes[index] != agent.config_hash)
        {
            continue;
        }
        for(const auto& tile : agent.tiles)
        {
            std::shared_ptr<const std::vector<uint8_t>> cache;
            if(!tile.voxel_cache.empty())
            {
                cache = std::make_shared<const std::vector<uint8_t>>(tile.voxel_cache);
            }
            const auto commit =
                world.set_tile(index, {tile.x, tile.z}, owner, tile.data, tile.source_hash, std::move(cache), tile.graph);
            added += commit == nav_tile_commit::added ? 1 : 0;
        }
    }
    return added;
}

auto get_nav_tile_polygon_count(const std::vector<uint8_t>& data) -> uint32_t
{
    if(data.size() < sizeof(dtMeshHeader))
    {
        return 0;
    }
    dtMeshHeader header{};
    std::memcpy(&header, data.data(), sizeof(header));
    if(header.magic != DT_NAVMESH_MAGIC || header.polyCount < 0)
    {
        return 0;
    }
    return uint32_t(header.polyCount);
}

auto is_nav_tile_whole(const std::vector<uint8_t>& data) -> bool
{
    if(data.size() < sizeof(dtMeshHeader))
    {
        return false;
    }
    dtMeshHeader header{};
    std::memcpy(&header, data.data(), sizeof(header));
    // Detour's addTile writes the last link of the tile's free list, so a whole tile has at least one.
    return header.magic == DT_NAVMESH_MAGIC && header.version == DT_NAVMESH_VERSION && header.polyCount > 0 &&
           header.maxLinkCount > 0 && get_nav_tile_bytes(header) == int64_t(data.size());
}

} // namespace unravel
