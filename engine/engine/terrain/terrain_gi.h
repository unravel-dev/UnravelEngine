#pragma once
#include <engine/engine_export.h>

#include <engine/rendering/gi/gi_mesh_cards.h>
#include <engine/rendering/gi/mesh_sdf.h>
#include <engine/rendering/gi/mesh_sdf_baker.h>

#include <memory>
#include <vector>

namespace unravel
{

struct terrain_layout;
struct terrain_tile;
class terrain_data;
class mesh;

/**
 * @brief What global illumination represents one terrain tile by, baked with the tile: a coarse grid of its surface
 * (the proxy its cards are captured from), the distance field of the surface at three voxel sizes, finest first, and
 * its card. Everything is in the terrain's local space, the tile at its place in it.
 */
struct terrain_tile_gi
{
    sdf_source_geometry proxy;
    std::vector<mesh_sdf> fields;
    gi_mesh_cards cards;
};

/**
 * @brief Bakes the GI representation of tile (@p tile_x, @p tile_z): the distance field straight from its heights (the
 * height above the surface along the slope's normal), with no triangle bake, and one card looking down on it.
 */
auto bake_terrain_tile_gi(const terrain_layout& layout, const terrain_tile& tile, uint32_t tile_x, uint32_t tile_z)
    -> std::shared_ptr<const terrain_tile_gi>;

/**
 * @brief The mesh global illumination places a terrain by: one submesh per tile, its proxy grid with the tile's fields
 * and cards, texture coordinates in metres within the tile as the terrain draws them. Null when no tile has its GI
 * baked.
 */
auto make_terrain_gi_mesh(const terrain_data& data) -> std::shared_ptr<mesh>;

} // namespace unravel
