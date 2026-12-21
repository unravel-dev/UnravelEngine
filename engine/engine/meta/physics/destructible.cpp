#include "destructible.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/compiled_file.hpp>
#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/rendering/mesh.hpp>
#include <engine/rendering/material.h>

#include <filesystem/file_istream.h>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/packed.hpp>
#include <serialization/types/string.hpp>
#include <serialization/types/vector.hpp>

#include <fstream>

namespace unravel
{

REFLECT(fracture_pattern)
{
    entt::meta_factory<fracture_pattern>{}
        .type("fracture_pattern"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fracture_pattern"},
            entt::attribute{"pretty_name", "Pattern"},
        })
        .data<fracture_pattern::uniform>("uniform"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "uniform"},
            entt::attribute{"pretty_name", "Uniform"},
            entt::attribute{"tooltip", "Pieces of similar size spread through the whole object. Use it for rock, concrete and wood."},
        })
        .data<fracture_pattern::clustered>("clustered"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "clustered"},
            entt::attribute{"pretty_name", "Clustered"},
            entt::attribute{"tooltip", "Small pieces gather around a few points and large ones fill the rest, as an object looks where it took a hit."},
        })
        .data<fracture_pattern::radial>("radial"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radial"},
            entt::attribute{"pretty_name", "Radial"},
            entt::attribute{"tooltip", "Rings and sectors around a point, cut straight through the object's thinnest side. Use it for glass and thin panels."},
        })
        .data<fracture_pattern::slices>("slices"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "slices"},
            entt::attribute{"pretty_name", "Slices"},
            entt::attribute{"tooltip", "Parallel slabs across one axis. Use it for planks, logs and shelves."},
        })
        .data<fracture_pattern::bricks>("bricks"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "bricks"},
            entt::attribute{"pretty_name", "Bricks"},
            entt::attribute{"tooltip", "Rows of boxes, every other row shifted. Use it for masonry walls."},
        });
}

REFLECT(fracture_axis)
{
    entt::meta_factory<fracture_axis>{}
        .type("fracture_axis"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fracture_axis"},
            entt::attribute{"pretty_name", "Axis"},
        })
        .data<fracture_axis::automatic>("automatic"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "automatic"},
            entt::attribute{"pretty_name", "Auto"},
            entt::attribute{"tooltip", "Chosen from the object's size: its thinnest side for radial cuts and its longest side for slices."},
        })
        .data<fracture_axis::x>("x"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "x"},
            entt::attribute{"pretty_name", "X"},
        })
        .data<fracture_axis::y>("y"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "y"},
            entt::attribute{"pretty_name", "Y"},
        })
        .data<fracture_axis::z>("z"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "z"},
            entt::attribute{"pretty_name", "Z"},
        });
}

// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace destructible_meta_detail
{
/// Whether the inspected recipe cuts by @p pattern.
auto recipe_uses(fracture_pattern pattern)
{
    return entt::property_predicate<bool>(
        [pattern](const entt::meta_any& object)
        {
            const auto* recipe = object.try_cast<destructible_recipe>();
            return recipe != nullptr && recipe->pattern == pattern;
        });
}
} // namespace destructible_meta_detail

REFLECT(destructible_recipe)
{
    using destructible_meta_detail::recipe_uses;
    const auto counts_pieces = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* recipe = object.try_cast<destructible_recipe>();
            return recipe != nullptr &&
                   (recipe->pattern == fracture_pattern::uniform || recipe->pattern == fracture_pattern::clustered);
        });

    entt::meta_factory<destructible_recipe>{}
        .type("destructible_recipe"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "destructible_recipe"},
            entt::attribute{"pretty_name", "Destructible"},
        })
        .data<&destructible_recipe::source>("source"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "source"},
            entt::attribute{"pretty_name", "Model"},
            entt::attribute{"tooltip", "The model that is cut into pieces. It must be closed, with no holes in its surface, for every piece to come out solid."},
        })
        .data<&destructible_recipe::pattern>("pattern"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "pattern"},
            entt::attribute{"pretty_name", "Pattern"},
            entt::attribute{"tooltip", "How the pieces are laid out."},
        })
        .data<&destructible_recipe::piece_count>("piece_count"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "piece_count"},
            entt::attribute{"pretty_name", "Pieces"},
            entt::attribute{"tooltip", "How many pieces to cut. A part of a piece that does not touch the rest becomes a piece of its own, so a concave model can end up with more."},
            entt::attribute{"min", 2u},
            entt::attribute{"max", 4000u},
            entt::attribute{"predicate", counts_pieces},
        })
        .data<&destructible_recipe::cluster_count>("cluster_count"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cluster_count"},
            entt::attribute{"pretty_name", "Clusters"},
            entt::attribute{"tooltip", "How many points the small pieces gather around."},
            entt::attribute{"min", 1u},
            entt::attribute{"max", 32u},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::clustered)},
        })
        .data<&destructible_recipe::cluster_spread>("cluster_spread"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cluster_spread"},
            entt::attribute{"pretty_name", "Cluster Spread"},
            entt::attribute{"tooltip", "How far the small pieces spread from their point, as a share of the object's size."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::clustered)},
        })
        .data<&destructible_recipe::radial_center>("radial_center"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radial_center"},
            entt::attribute{"pretty_name", "Center"},
            entt::attribute{"tooltip", "Where the rings are centred, in meters from the middle of the object, in the object's own space."},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::radial)},
        })
        .data<&destructible_recipe::radial_axis>("radial_axis"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radial_axis"},
            entt::attribute{"pretty_name", "Axis"},
            entt::attribute{"tooltip", "The axis the cuts run along, straight through the object. Auto takes the object's thinnest side."},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::radial)},
        })
        .data<&destructible_recipe::radial_rings>("radial_rings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radial_rings"},
            entt::attribute{"pretty_name", "Rings"},
            entt::attribute{"tooltip", "How many rings of pieces surround the centre."},
            entt::attribute{"min", 1u},
            entt::attribute{"max", 32u},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::radial)},
        })
        .data<&destructible_recipe::radial_sectors>("radial_sectors"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radial_sectors"},
            entt::attribute{"pretty_name", "Sectors"},
            entt::attribute{"tooltip", "How many pieces each ring has."},
            entt::attribute{"min", 3u},
            entt::attribute{"max", 64u},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::radial)},
        })
        .data<&destructible_recipe::radial_jitter>("radial_jitter"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "radial_jitter"},
            entt::attribute{"pretty_name", "Jitter"},
            entt::attribute{"tooltip", "How far the pieces stray from a regular pattern: 0 cuts even rings and sectors, 1 the most irregular shards."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::radial)},
        })
        .data<&destructible_recipe::slice_axis>("slice_axis"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "slice_axis"},
            entt::attribute{"pretty_name", "Axis"},
            entt::attribute{"tooltip", "The axis the slabs are stacked along. Auto takes the object's longest side."},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::slices)},
        })
        .data<&destructible_recipe::slice_count>("slice_count"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "slice_count"},
            entt::attribute{"pretty_name", "Slices"},
            entt::attribute{"tooltip", "How many slabs the object is cut into."},
            entt::attribute{"min", 2u},
            entt::attribute{"max", 256u},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::slices)},
        })
        .data<&destructible_recipe::slice_jitter>("slice_jitter"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "slice_jitter"},
            entt::attribute{"pretty_name", "Jitter"},
            entt::attribute{"tooltip", "How far the cuts stray from even spacing and how much they tilt: 0 cuts even, parallel slabs."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::slices)},
        })
        .data<&destructible_recipe::brick_size>("brick_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "brick_size"},
            entt::attribute{"pretty_name", "Brick Size"},
            entt::attribute{"tooltip", "The size of one brick in meters: its length along the object's longer horizontal side, its height and its depth."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::bricks)},
        })
        .data<&destructible_recipe::brick_row_offset>("brick_row_offset"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "brick_row_offset"},
            entt::attribute{"pretty_name", "Row Offset"},
            entt::attribute{"tooltip", "How far every other row of bricks is shifted, as a share of a brick's length."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", recipe_uses(fracture_pattern::bricks)},
        })
        .data<&destructible_recipe::chunk_count>("chunk_count"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "chunk_count"},
            entt::attribute{"pretty_name", "Chunks"},
            entt::attribute{"tooltip", "How many larger groups the pieces are cut inside, 0 for none. A large object, such as a building, breaks along these groups first and keeps fewer bodies while its chunks hold together."},
            entt::attribute{"min", 0u},
            entt::attribute{"max", 256u},
        })
        .data<&destructible_recipe::seed>("seed"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "seed"},
            entt::attribute{"pretty_name", "Seed"},
            entt::attribute{"tooltip", "Another seed cuts other pieces of the same size and number. The same seed always cuts the same pieces."},
        })
        .data<&destructible_recipe::min_piece_volume>("min_piece_volume"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "min_piece_volume"},
            entt::attribute{"pretty_name", "Min Piece Volume"},
            entt::attribute{"tooltip", "Pieces smaller than this, in cubic meters, join the neighbour they share the most face with. Use it to keep slivers out of the debris."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.0001f},
        })
        .data<&destructible_recipe::cut_scale>("cut_scale"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cut_scale"},
            entt::attribute{"pretty_name", "Cut For Scale"},
            entt::attribute{"tooltip", "The scale the model is drawn at in the scene. It is cut as if stretched by it, so a cube scaled into a wall breaks into even pieces like a wall, and Brick Size and Min Piece Volume are measured at that size. Make From Model on an entity sets it from the entity's scale."},
            entt::attribute{"min", 0.001f},
            entt::attribute{"step", 0.01f},
        })
        .data<&destructible_recipe::interior_material>("interior_material"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "interior_material"},
            entt::attribute{"pretty_name", "Interior Material"},
            entt::attribute{"tooltip", "The material of the faces the cut opens inside the object. Without one they show the model's first material."},
        })
        .data<&destructible_recipe::interior_uv_scale>("interior_uv_scale"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "interior_uv_scale"},
            entt::attribute{"pretty_name", "Interior UV Scale"},
            entt::attribute{"tooltip", "Meters per texture repeat on the faces the cut opens."},
            entt::attribute{"min", 0.001f},
            entt::attribute{"step", 0.01f},
        });
}

SAVE(destructible_recipe)
{
    try_save(ar, ser20::make_nvp("version", destructible_recipe::current_version));
    try_save(ar, ser20::make_nvp("source", obj.source));
    try_save(ar, ser20::make_nvp("pattern", obj.pattern));
    try_save(ar, ser20::make_nvp("piece_count", obj.piece_count));
    try_save(ar, ser20::make_nvp("chunk_count", obj.chunk_count));
    try_save(ar, ser20::make_nvp("seed", obj.seed));
    try_save(ar, ser20::make_nvp("cluster_count", obj.cluster_count));
    try_save(ar, ser20::make_nvp("cluster_spread", obj.cluster_spread));
    try_save(ar, ser20::make_nvp("radial_center", obj.radial_center));
    try_save(ar, ser20::make_nvp("radial_axis", obj.radial_axis));
    try_save(ar, ser20::make_nvp("radial_rings", obj.radial_rings));
    try_save(ar, ser20::make_nvp("radial_sectors", obj.radial_sectors));
    try_save(ar, ser20::make_nvp("radial_jitter", obj.radial_jitter));
    try_save(ar, ser20::make_nvp("slice_axis", obj.slice_axis));
    try_save(ar, ser20::make_nvp("slice_count", obj.slice_count));
    try_save(ar, ser20::make_nvp("slice_jitter", obj.slice_jitter));
    try_save(ar, ser20::make_nvp("brick_size", obj.brick_size));
    try_save(ar, ser20::make_nvp("brick_row_offset", obj.brick_row_offset));
    try_save(ar, ser20::make_nvp("interior_material", obj.interior_material));
    try_save(ar, ser20::make_nvp("interior_uv_scale", obj.interior_uv_scale));
    try_save(ar, ser20::make_nvp("min_piece_volume", obj.min_piece_volume));
    try_save(ar, ser20::make_nvp("cut_scale", obj.cut_scale));
    // Changes here should be reflected in ex::get_format_version<destructible>() in asset_extensions.h
}
SAVE_INSTANTIATE(destructible_recipe, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible_recipe, ser20::oarchive_binary_t);

LOAD(destructible_recipe)
{
    obj.version = 0;
    try_load(ar, ser20::make_nvp("version", obj.version));
    try_load(ar, ser20::make_nvp("source", obj.source));
    try_load(ar, ser20::make_nvp("pattern", obj.pattern));
    try_load(ar, ser20::make_nvp("piece_count", obj.piece_count));
    try_load(ar, ser20::make_nvp("chunk_count", obj.chunk_count));
    try_load(ar, ser20::make_nvp("seed", obj.seed));
    try_load(ar, ser20::make_nvp("cluster_count", obj.cluster_count));
    try_load(ar, ser20::make_nvp("cluster_spread", obj.cluster_spread));
    try_load(ar, ser20::make_nvp("radial_center", obj.radial_center));
    try_load(ar, ser20::make_nvp("radial_axis", obj.radial_axis));
    try_load(ar, ser20::make_nvp("radial_rings", obj.radial_rings));
    try_load(ar, ser20::make_nvp("radial_sectors", obj.radial_sectors));
    try_load(ar, ser20::make_nvp("radial_jitter", obj.radial_jitter));
    try_load(ar, ser20::make_nvp("slice_axis", obj.slice_axis));
    try_load(ar, ser20::make_nvp("slice_count", obj.slice_count));
    try_load(ar, ser20::make_nvp("slice_jitter", obj.slice_jitter));
    try_load(ar, ser20::make_nvp("brick_size", obj.brick_size));
    try_load(ar, ser20::make_nvp("brick_row_offset", obj.brick_row_offset));
    try_load(ar, ser20::make_nvp("interior_material", obj.interior_material));
    try_load(ar, ser20::make_nvp("interior_uv_scale", obj.interior_uv_scale));
    try_load(ar, ser20::make_nvp("min_piece_volume", obj.min_piece_volume));
    try_load(ar, ser20::make_nvp("cut_scale", obj.cut_scale));
    // A recipe from an older format is read by the rules above and written in the current one when it is saved.
    obj.version = destructible_recipe::current_version;
}
LOAD_INSTANTIATE(destructible_recipe, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible_recipe, ser20::iarchive_binary_t);

SAVE(destructible_piece)
{
    try_save(ar, ser20::make_nvp("center_of_mass", obj.center_of_mass));
    try_save(ar, ser20::make_nvp("volume", obj.volume));
    try_save(ar, ser20::make_nvp("bounds_min", obj.bounds_min));
    try_save(ar, ser20::make_nvp("bounds_max", obj.bounds_max));
    try_save(ar, ser20::make_nvp("first_bond", obj.first_bond));
    try_save(ar, ser20::make_nvp("bond_count", obj.bond_count));
    try_save(ar, ser20::make_nvp("first_hull_point", obj.first_hull_point));
    try_save(ar, ser20::make_nvp("hull_point_count", obj.hull_point_count));
    try_save(ar, ser20::make_nvp("hull_offset", obj.hull_offset));
    try_save(ar, ser20::make_nvp("hull_size", obj.hull_size));
}
SAVE_INSTANTIATE(destructible_piece, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible_piece, ser20::oarchive_binary_t);

LOAD(destructible_piece)
{
    try_load(ar, ser20::make_nvp("center_of_mass", obj.center_of_mass));
    try_load(ar, ser20::make_nvp("volume", obj.volume));
    try_load(ar, ser20::make_nvp("bounds_min", obj.bounds_min));
    try_load(ar, ser20::make_nvp("bounds_max", obj.bounds_max));
    try_load(ar, ser20::make_nvp("first_bond", obj.first_bond));
    try_load(ar, ser20::make_nvp("bond_count", obj.bond_count));
    try_load(ar, ser20::make_nvp("first_hull_point", obj.first_hull_point));
    try_load(ar, ser20::make_nvp("hull_point_count", obj.hull_point_count));
    try_load(ar, ser20::make_nvp("hull_offset", obj.hull_offset));
    try_load(ar, ser20::make_nvp("hull_size", obj.hull_size));
}
LOAD_INSTANTIATE(destructible_piece, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible_piece, ser20::iarchive_binary_t);

SAVE(destructible_bond)
{
    try_save(ar, ser20::make_nvp("a", obj.a));
    try_save(ar, ser20::make_nvp("b", obj.b));
    try_save(ar, ser20::make_nvp("area", obj.area));
    try_save(ar, ser20::make_nvp("centroid", obj.centroid));
    try_save(ar, ser20::make_nvp("normal", obj.normal));
}
SAVE_INSTANTIATE(destructible_bond, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible_bond, ser20::oarchive_binary_t);

LOAD(destructible_bond)
{
    try_load(ar, ser20::make_nvp("a", obj.a));
    try_load(ar, ser20::make_nvp("b", obj.b));
    try_load(ar, ser20::make_nvp("area", obj.area));
    try_load(ar, ser20::make_nvp("centroid", obj.centroid));
    try_load(ar, ser20::make_nvp("normal", obj.normal));
}
LOAD_INSTANTIATE(destructible_bond, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible_bond, ser20::iarchive_binary_t);

SAVE(destructible_chunk)
{
    try_save(ar, ser20::make_nvp("first_piece", obj.first_piece));
    try_save(ar, ser20::make_nvp("piece_count", obj.piece_count));
    try_save(ar, ser20::make_nvp("hull_offset", obj.hull_offset));
    try_save(ar, ser20::make_nvp("hull_size", obj.hull_size));
}
SAVE_INSTANTIATE(destructible_chunk, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible_chunk, ser20::oarchive_binary_t);

LOAD(destructible_chunk)
{
    try_load(ar, ser20::make_nvp("first_piece", obj.first_piece));
    try_load(ar, ser20::make_nvp("piece_count", obj.piece_count));
    try_load(ar, ser20::make_nvp("hull_offset", obj.hull_offset));
    try_load(ar, ser20::make_nvp("hull_size", obj.hull_size));
}
LOAD_INSTANTIATE(destructible_chunk, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible_chunk, ser20::iarchive_binary_t);

SAVE(destructible_gi_part)
{
    try_save(ar, ser20::make_nvp("first", obj.first));
    try_save(ar, ser20::make_nvp("count", obj.count));
    try_save(ar, ser20::make_nvp("first_child", obj.first_child));
}
SAVE_INSTANTIATE(destructible_gi_part, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible_gi_part, ser20::oarchive_binary_t);

LOAD(destructible_gi_part)
{
    try_load(ar, ser20::make_nvp("first", obj.first));
    try_load(ar, ser20::make_nvp("count", obj.count));
    try_load(ar, ser20::make_nvp("first_child", obj.first_child));
}
LOAD_INSTANTIATE(destructible_gi_part, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible_gi_part, ser20::iarchive_binary_t);

SAVE(destructible_report)
{
    try_save(ar, ser20::make_nvp("open_edge_count", obj.open_edge_count));
    try_save(ar, ser20::make_nvp("open_cap_outlines", obj.open_cap_outlines));
    try_save(ar, ser20::make_nvp("merged_piece_count", obj.merged_piece_count));
    try_save(ar, ser20::make_nvp("total_volume", obj.total_volume));
    try_save(ar, ser20::make_nvp("source_triangle_count", obj.source_triangle_count));
    try_save(ar, ser20::make_nvp("warnings", obj.warnings));
}
SAVE_INSTANTIATE(destructible_report, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible_report, ser20::oarchive_binary_t);

LOAD(destructible_report)
{
    try_load(ar, ser20::make_nvp("open_edge_count", obj.open_edge_count));
    try_load(ar, ser20::make_nvp("open_cap_outlines", obj.open_cap_outlines));
    try_load(ar, ser20::make_nvp("merged_piece_count", obj.merged_piece_count));
    try_load(ar, ser20::make_nvp("total_volume", obj.total_volume));
    try_load(ar, ser20::make_nvp("source_triangle_count", obj.source_triangle_count));
    try_load(ar, ser20::make_nvp("warnings", obj.warnings));
}
LOAD_INSTANTIATE(destructible_report, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible_report, ser20::iarchive_binary_t);

namespace destructible_meta_detail
{
/// The bytes of @p bytes as a plain list, which a binary document stores in one block.
auto to_byte_list(const aligned_bytes& bytes) -> std::vector<std::uint8_t>
{
    return std::vector<std::uint8_t>(bytes.data(), bytes.data() + bytes.size());
}
} // namespace destructible_meta_detail

SAVE(destructible)
{
    using destructible_meta_detail::to_byte_list;
    try_save(ar, ser20::make_nvp("recipe", obj.recipe));
    try_save(ar, ser20::make_nvp("pieces", serialization::packed(obj.pieces)));
    try_save(ar, ser20::make_nvp("bonds", serialization::packed(obj.bonds)));
    try_save(ar, ser20::make_nvp("piece_bonds", obj.piece_bonds));
    try_save(ar, ser20::make_nvp("chunks", serialization::packed(obj.chunks)));
    try_save(ar, ser20::make_nvp("hull_points", obj.hull_points));
    try_save(ar, ser20::make_nvp("hull_bytes", to_byte_list(obj.hull_bytes)));
    try_save(ar, ser20::make_nvp("compound_bytes", to_byte_list(obj.compound_bytes)));
    try_save(ar, ser20::make_nvp("bounds_min", obj.bounds_min));
    try_save(ar, ser20::make_nvp("bounds_max", obj.bounds_max));
    try_save(ar, ser20::make_nvp("report", obj.report));
    try_save(ar, ser20::make_nvp("interior_slot", obj.interior_slot));
    try_save(ar, ser20::make_nvp("pieces_mesh", obj.pieces_mesh_data));
    try_save(ar, ser20::make_nvp("gi_parts", serialization::packed(obj.gi_parts)));
    try_save(ar, ser20::make_nvp("gi_part_pieces", obj.gi_part_pieces));
    try_save(ar, ser20::make_nvp("gi_mesh", obj.gi_mesh_data));
    // Changes here should be reflected in ex::get_format_version<destructible>() in asset_extensions.h
}
SAVE_INSTANTIATE(destructible, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(destructible, ser20::oarchive_binary_t);

LOAD(destructible)
{
    try_load(ar, ser20::make_nvp("recipe", obj.recipe));
    try_load(ar, ser20::make_nvp("pieces", serialization::packed(obj.pieces)));
    try_load(ar, ser20::make_nvp("bonds", serialization::packed(obj.bonds)));
    try_load(ar, ser20::make_nvp("piece_bonds", obj.piece_bonds));
    try_load(ar, ser20::make_nvp("chunks", serialization::packed(obj.chunks)));
    try_load(ar, ser20::make_nvp("hull_points", obj.hull_points));
    std::vector<std::uint8_t> bytes;
    if(try_load(ar, ser20::make_nvp("hull_bytes", bytes)))
    {
        obj.hull_bytes.assign(bytes.data(), bytes.size());
    }
    bytes.clear();
    if(try_load(ar, ser20::make_nvp("compound_bytes", bytes)))
    {
        obj.compound_bytes.assign(bytes.data(), bytes.size());
    }
    try_load(ar, ser20::make_nvp("bounds_min", obj.bounds_min));
    try_load(ar, ser20::make_nvp("bounds_max", obj.bounds_max));
    try_load(ar, ser20::make_nvp("report", obj.report));
    try_load(ar, ser20::make_nvp("interior_slot", obj.interior_slot));
    try_load(ar, ser20::make_nvp("pieces_mesh", obj.pieces_mesh_data));
    try_load(ar, ser20::make_nvp("gi_parts", serialization::packed(obj.gi_parts)));
    try_load(ar, ser20::make_nvp("gi_part_pieces", obj.gi_part_pieces));
    try_load(ar, ser20::make_nvp("gi_mesh", obj.gi_mesh_data));
}
LOAD_INSTANTIATE(destructible, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(destructible, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const destructible::sptr& obj)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("destructible", obj->recipe));
    }
}

void save_to_file_bin(const std::string& absolute_path, const destructible::sptr& obj)
{
    write_compiled_file(absolute_path, "destructible", *obj);
}

auto load_from_file(const std::string& absolute_path, destructible::sptr& obj) -> bool
{
    fs::file_istream input(absolute_path);
    if(!input.is_open())
    {
        return false;
    }
    auto ar = ser20::create_iarchive_associative(input);
    return try_load(ar, ser20::make_nvp("destructible", obj->recipe));
}

auto load_from_file_bin(const std::string& absolute_path, destructible::sptr& obj) -> bool
{
    return load_compiled_file(absolute_path, "destructible", *obj);
}

auto load_piece_count_from_file_bin(const std::string& absolute_path, std::uint32_t& count) -> bool
{
    auto input = fs::open_readable_stream(absolute_path);
    if(!input)
    {
        return false;
    }
    // The recipe comes first and takes a few hundred bytes; the pieces' list starts with its count.
    constexpr size_t head_bytes = 16 * 1024;
    return serialization::read_binary_head(*input,
                                           head_bytes,
                                           [&](auto& ar)
                                           {
                                               if(!ar.hasNextName("destructible"))
                                               {
                                                   return false;
                                               }
                                               ar.setNextName("destructible");
                                               ar.startNode();
                                               destructible_recipe recipe;
                                               const bool has_pieces = try_load(ar, ser20::make_nvp("recipe", recipe)) &&
                                                                       ar.hasNextName("pieces");
                                               if(has_pieces)
                                               {
                                                   ar.setNextName("pieces");
                                                   count = static_cast<std::uint32_t>(ar.loadListCount());
                                               }
                                               ar.finishNode();
                                               return has_pieces;
                                           });
}

} // namespace unravel
