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
    if(!loaded || !data->is_current())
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
    return read_nav_data_buffer(file.data, file.size);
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

} // namespace unravel
