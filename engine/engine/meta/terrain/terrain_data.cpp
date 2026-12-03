#include "terrain_data.hpp"

#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/core/math/bbox.hpp>
#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/rendering/gi/gi_mesh_cards.hpp>
#include <engine/meta/rendering/gi/mesh_sdf.hpp>
#include <engine/terrain/terrain_gi.h>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/packed.hpp>
#include <serialization/types/vector.hpp>

namespace unravel
{

REFLECT(terrain_layout)
{
    entt::meta_factory<terrain_layout>{}
        .type("terrain_layout"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "terrain_layout"},
            entt::attribute{"pretty_name", "Terrain Layout"},
        })
        .data<&terrain_layout::sample_spacing>("sample_spacing"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sample_spacing"},
            entt::attribute{"pretty_name", "Sample Spacing"},
            entt::attribute{"min", 0.05f},
            entt::attribute{"max", 64.0f},
            entt::attribute{"step", 0.05f},
            entt::attribute{"tooltip", "Metres between neighbouring height samples. Smaller holds finer detail and costs memory, collision and drawing in proportion to the samples."},
        })
        .data<&terrain_layout::tile_quads>("tile_quads"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "tile_quads"},
            entt::attribute{"pretty_name", "Tile Resolution"},
            entt::attribute{"min", terrain_layout::MIN_TILE_QUADS},
            entt::attribute{"max", terrain_layout::MAX_TILE_QUADS},
            entt::attribute{"tooltip", "Quads along a tile's edge, a power of two from 32 to 1024 (other values are rounded down). A tile is the unit of collision and of rebuilding after an edit."},
        })
        .data<&terrain_layout::tiles_x>("tiles_x"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "tiles_x"},
            entt::attribute{"pretty_name", "Tiles X"},
            entt::attribute{"min", 1u},
            entt::attribute{"max", terrain_layout::MAX_TILES},
            entt::attribute{"tooltip", "Tiles across the entity's X axis."},
        })
        .data<&terrain_layout::tiles_z>("tiles_z"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "tiles_z"},
            entt::attribute{"pretty_name", "Tiles Z"},
            entt::attribute{"min", 1u},
            entt::attribute{"max", terrain_layout::MAX_TILES},
            entt::attribute{"tooltip", "Tiles along the entity's Z axis."},
        })
        .data<&terrain_layout::height_min>("height_min"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height_min"},
            entt::attribute{"pretty_name", "Lowest Height"},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The lowest height a sample can take, in metres above the entity. Heights are stored in 65536 steps between Lowest Height and Highest Height, so a narrower range is finer."},
        })
        .data<&terrain_layout::height_max>("height_max"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "height_max"},
            entt::attribute{"pretty_name", "Highest Height"},
            entt::attribute{"step", 1.0f},
            entt::attribute{"tooltip", "The highest height a sample can take, in metres above the entity."},
        });
}

SAVE(terrain_layout)
{
    try_save(ar, ser20::make_nvp("sample_spacing", obj.sample_spacing));
    try_save(ar, ser20::make_nvp("tile_quads", obj.tile_quads));
    try_save(ar, ser20::make_nvp("tiles_x", obj.tiles_x));
    try_save(ar, ser20::make_nvp("tiles_z", obj.tiles_z));
    try_save(ar, ser20::make_nvp("height_min", obj.height_min));
    try_save(ar, ser20::make_nvp("height_max", obj.height_max));
}
SAVE_INSTANTIATE(terrain_layout, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(terrain_layout, ser20::oarchive_binary_t);

LOAD(terrain_layout)
{
    try_load(ar, ser20::make_nvp("sample_spacing", obj.sample_spacing));
    try_load(ar, ser20::make_nvp("tile_quads", obj.tile_quads));
    try_load(ar, ser20::make_nvp("tiles_x", obj.tiles_x));
    try_load(ar, ser20::make_nvp("tiles_z", obj.tiles_z));
    try_load(ar, ser20::make_nvp("height_min", obj.height_min));
    try_load(ar, ser20::make_nvp("height_max", obj.height_max));
}
LOAD_INSTANTIATE(terrain_layout, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(terrain_layout, ser20::iarchive_binary_t);

SAVE(terrain_tile)
{
    try_save(ar, ser20::make_nvp("atlas", serialization::packed(obj.atlas)));
    try_save(ar, ser20::make_nvp("node_bounds", serialization::packed(obj.node_bounds)));
    try_save(ar, ser20::make_nvp("node_errors", serialization::packed(obj.node_errors)));
    try_save(ar, ser20::make_nvp("holes", serialization::packed(obj.holes)));
    try_save(ar, ser20::make_nvp("box3d_height_field", serialization::packed(obj.box3d_height_field)));
    try_save(ar, ser20::make_nvp("control", serialization::packed(obj.control)));
    const bool has_gi = obj.gi != nullptr;
    try_save(ar, ser20::make_nvp("has_gi", has_gi));
    if(has_gi)
    {
        try_save(ar, ser20::make_nvp("gi_positions", obj.gi->proxy.positions));
        try_save(ar, ser20::make_nvp("gi_indices", serialization::packed(obj.gi->proxy.indices)));
        try_save(ar, ser20::make_nvp("gi_bounds", obj.gi->proxy.bounds));
        try_save(ar, ser20::make_nvp("gi_fields", obj.gi->fields));
        try_save(ar, ser20::make_nvp("gi_cards", obj.gi->cards));
    }
}
SAVE_INSTANTIATE(terrain_tile, ser20::oarchive_binary_t);

LOAD(terrain_tile)
{
    try_load(ar, ser20::make_nvp("atlas", serialization::packed(obj.atlas)));
    try_load(ar, ser20::make_nvp("node_bounds", serialization::packed(obj.node_bounds)));
    try_load(ar, ser20::make_nvp("node_errors", serialization::packed(obj.node_errors)));
    try_load(ar, ser20::make_nvp("holes", serialization::packed(obj.holes)));
    try_load(ar, ser20::make_nvp("box3d_height_field", serialization::packed(obj.box3d_height_field)));
    try_load(ar, ser20::make_nvp("control", serialization::packed(obj.control)));
    bool has_gi = false;
    try_load(ar, ser20::make_nvp("has_gi", has_gi));
    obj.gi.reset();
    if(has_gi)
    {
        auto gi = std::make_shared<terrain_tile_gi>();
        try_load(ar, ser20::make_nvp("gi_positions", gi->proxy.positions));
        try_load(ar, ser20::make_nvp("gi_indices", serialization::packed(gi->proxy.indices)));
        try_load(ar, ser20::make_nvp("gi_bounds", gi->proxy.bounds));
        try_load(ar, ser20::make_nvp("gi_fields", gi->fields));
        try_load(ar, ser20::make_nvp("gi_cards", gi->cards));
        obj.gi = std::move(gi);
    }
}
LOAD_INSTANTIATE(terrain_tile, ser20::iarchive_binary_t);

SAVE(terrain_data)
{
    try_save(ar, ser20::make_nvp("layout", obj.layout));
    try_save(ar, ser20::make_nvp("key", obj.key));
    try_save(ar, ser20::make_nvp("tiles", obj.tiles));
}
SAVE_INSTANTIATE(terrain_data, ser20::oarchive_binary_t);

LOAD(terrain_data)
{
    try_load(ar, ser20::make_nvp("layout", obj.layout));
    try_load(ar, ser20::make_nvp("key", obj.key));
    try_load(ar, ser20::make_nvp("tiles", obj.tiles));
}
LOAD_INSTANTIATE(terrain_data, ser20::iarchive_binary_t);

} // namespace unravel
