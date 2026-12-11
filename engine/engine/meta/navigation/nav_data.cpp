#include "nav_data.hpp"

#include <serialization/binary_archive.h>
#include <serialization/types/packed.hpp>
#include <serialization/types/string.hpp>
#include <serialization/types/vector.hpp>

namespace unravel
{

SAVE(nav_data_tile)
{
    try_save(ar, ser20::make_nvp("x", obj.x));
    try_save(ar, ser20::make_nvp("z", obj.z));
    try_save(ar, ser20::make_nvp("layer", obj.layer));
    try_save(ar, ser20::make_nvp("source_hash", obj.source_hash));
    try_save(ar, ser20::make_nvp("data", serialization::packed(obj.data)));
    static const std::vector<uint8_t> no_cache;
    try_save(ar, ser20::make_nvp("voxel_cache", serialization::packed(obj.voxel_cache ? *obj.voxel_cache : no_cache)));
    static const nav_tile_graph no_graph;
    const auto& graph = obj.graph ? *obj.graph : no_graph;
    try_save(ar, ser20::make_nvp("graph_polygon_count", graph.polygon_count));
    try_save(ar, ser20::make_nvp("graph_rows", serialization::packed(graph.rows)));
    try_save(ar, ser20::make_nvp("graph_costs", serialization::packed(graph.costs)));
    try_save(ar, ser20::make_nvp("graph_unit", graph.unit));
}
SAVE_INSTANTIATE(nav_data_tile, ser20::oarchive_binary_t);

LOAD(nav_data_tile)
{
    try_load(ar, ser20::make_nvp("x", obj.x));
    try_load(ar, ser20::make_nvp("z", obj.z));
    try_load(ar, ser20::make_nvp("layer", obj.layer));
    try_load(ar, ser20::make_nvp("source_hash", obj.source_hash));
    try_load(ar, ser20::make_nvp("data", serialization::packed(obj.data)));
    std::vector<uint8_t> voxel_cache;
    try_load(ar, ser20::make_nvp("voxel_cache", serialization::packed(voxel_cache)));
    obj.voxel_cache = voxel_cache.empty() ? nullptr : std::make_shared<const std::vector<uint8_t>>(std::move(voxel_cache));
    auto graph = std::make_shared<nav_tile_graph>();
    try_load(ar, ser20::make_nvp("graph_polygon_count", graph->polygon_count));
    try_load(ar, ser20::make_nvp("graph_rows", serialization::packed(graph->rows)));
    try_load(ar, ser20::make_nvp("graph_costs", serialization::packed(graph->costs)));
    try_load(ar, ser20::make_nvp("graph_unit", graph->unit));
    obj.graph = graph->polygon_count > 0 && graph->is_whole() ? std::move(graph) : nullptr;
}
LOAD_INSTANTIATE(nav_data_tile, ser20::iarchive_binary_t);

SAVE(nav_data_agent_type)
{
    try_save(ar, ser20::make_nvp("name", obj.name));
    try_save(ar, ser20::make_nvp("config_hash", obj.config_hash));
    try_save(ar, ser20::make_nvp("tiles", obj.tiles));
}
SAVE_INSTANTIATE(nav_data_agent_type, ser20::oarchive_binary_t);

LOAD(nav_data_agent_type)
{
    try_load(ar, ser20::make_nvp("name", obj.name));
    try_load(ar, ser20::make_nvp("config_hash", obj.config_hash));
    try_load(ar, ser20::make_nvp("tiles", obj.tiles));
}
LOAD_INSTANTIATE(nav_data_agent_type, ser20::iarchive_binary_t);

SAVE(nav_data)
{
    try_save(ar, ser20::make_nvp("key", obj.key));
    try_save(ar, ser20::make_nvp("detour_version", obj.detour_version));
    try_save(ar, ser20::make_nvp("tile_size", obj.tile_size));
    try_save(ar, ser20::make_nvp("agent_types", obj.agent_types));
}
SAVE_INSTANTIATE(nav_data, ser20::oarchive_binary_t);

LOAD(nav_data)
{
    try_load(ar, ser20::make_nvp("key", obj.key));
    try_load(ar, ser20::make_nvp("detour_version", obj.detour_version));
    try_load(ar, ser20::make_nvp("tile_size", obj.tile_size));
    try_load(ar, ser20::make_nvp("agent_types", obj.agent_types));
}
LOAD_INSTANTIATE(nav_data, ser20::iarchive_binary_t);

} // namespace unravel
