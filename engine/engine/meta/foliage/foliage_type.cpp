#include "foliage_type.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/core/compiled_file.hpp>
#include <engine/meta/core/math/vector.hpp>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/mesh.h>

#include <filesystem/file_istream.h>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/packed.hpp>
#include <serialization/types/vector.hpp>

#include <fstream>

namespace unravel
{

REFLECT(foliage_type)
{
    entt::meta_factory<foliage_type>{}
        .type("foliage_type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "foliage_type"},
            entt::attribute{"pretty_name", "Foliage Type"},
        })
        .data<&foliage_type::mesh_asset>("mesh"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mesh"},
            entt::attribute{"pretty_name", "Mesh"},
            entt::attribute{"tooltip", "The mesh every plant of this type draws, with the levels of detail its import made."},
        })
        .data<&foliage_type::materials>("materials"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "materials"},
            entt::attribute{"pretty_name", "Materials"},
            entt::attribute{"tooltip", "One material per material slot of the mesh. A slot left empty draws the mesh's imported material."},
            entt::attribute{"element_label", "Slot"},
            entt::attribute{"material_domain", get_material_domain_key(material_domain::surface)},
        })
        .data<&foliage_type::lod_screen_sizes>("lod_screen_sizes"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "lod_screen_sizes"},
            entt::attribute{"pretty_name", "LOD Screen Sizes"},
            entt::attribute{"tooltip", "The share of the view's height each level of detail is drawn down to, level 0 first. Empty takes the models' steps: 1.0, 0.3, then half of the one before."},
            entt::attribute{"element_label", "LOD"},
        })
        .data<&foliage_type::cull_screen_size>("cull_screen_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cull_screen_size"},
            entt::attribute{"pretty_name", "Cull Screen Size"},
            entt::attribute{"tooltip", "Below this share of the view's height a plant is not drawn and casts no shadow. It fades out just above it."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.001f},
        })
        .data<&foliage_type::fade_width>("fade_width"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fade_width"},
            entt::attribute{"pretty_name", "Fade Width"},
            entt::attribute{"tooltip", "The share of a level's screen size over which it dithers into the next level, and of the Cull Screen Size over which a plant dithers out, so no change pops. 0 switches at once."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::max_distance>("max_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_distance"},
            entt::attribute{"pretty_name", "Max Distance"},
            entt::attribute{"tooltip", "Metres from the camera past which a plant is not drawn, whatever its size on screen. 0 sets no limit."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&foliage_type::casts_shadows>("casts_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "casts_shadows"},
            entt::attribute{"pretty_name", "Casts Shadows"},
            entt::attribute{"tooltip", "Plants of this type cast shadows."},
        })
        .data<&foliage_type::shadow_distance>("shadow_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "shadow_distance"},
            entt::attribute{"pretty_name", "Shadow Distance"},
            entt::attribute{"tooltip", "Metres from the camera within which a plant casts its shadow. 0 casts it as far as the plant is drawn."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&foliage_type::scale_range>("scale_range"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "scale_range"},
            entt::attribute{"pretty_name", "Scale Range"},
            entt::attribute{"tooltip", "The smallest and the largest scale a brush gives a new plant."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::random_yaw>("random_yaw"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "random_yaw"},
            entt::attribute{"pretty_name", "Random Yaw"},
            entt::attribute{"tooltip", "A brush turns each new plant to a random direction about its up axis."},
        })
        .data<&foliage_type::align_to_normal>("align_to_normal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "align_to_normal"},
            entt::attribute{"pretty_name", "Align To Normal"},
            entt::attribute{"tooltip", "How far a new plant leans from straight up toward the ground's slope: 0 stands upright, 1 stands square to the ground."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::sink>("sink"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sink"},
            entt::attribute{"pretty_name", "Sink"},
            entt::attribute{"tooltip", "Metres a brush sets a new plant into the ground, so its base does not float on a slope."},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::min_spacing>("min_spacing"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "min_spacing"},
            entt::attribute{"pretty_name", "Min Spacing"},
            entt::attribute{"tooltip", "The least distance in metres a brush keeps between two plants of this type."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&foliage_type::density>("density"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "density"},
            entt::attribute{"pretty_name", "Density"},
            entt::attribute{"tooltip", "The plants a brush places on 100 square metres at full density."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&foliage_type::max_slope>("max_slope"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_slope"},
            entt::attribute{"pretty_name", "Max Slope"},
            entt::attribute{"tooltip", "A brush places no plant on ground steeper than this many degrees."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 90.0f},
            entt::attribute{"step", 1.0f},
        });
}

SAVE(foliage_type)
{
    try_save(ar, ser20::make_nvp("mesh", obj.mesh_asset));
    try_save(ar, ser20::make_nvp("materials", obj.materials));
    try_save(ar, ser20::make_nvp("lod_screen_sizes", obj.lod_screen_sizes));
    try_save(ar, ser20::make_nvp("cull_screen_size", obj.cull_screen_size));
    try_save(ar, ser20::make_nvp("fade_width", obj.fade_width));
    try_save(ar, ser20::make_nvp("max_distance", obj.max_distance));
    try_save(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_save(ar, ser20::make_nvp("shadow_distance", obj.shadow_distance));
    try_save(ar, ser20::make_nvp("scale_range", obj.scale_range));
    try_save(ar, ser20::make_nvp("random_yaw", obj.random_yaw));
    try_save(ar, ser20::make_nvp("align_to_normal", obj.align_to_normal));
    try_save(ar, ser20::make_nvp("sink", obj.sink));
    try_save(ar, ser20::make_nvp("min_spacing", obj.min_spacing));
    try_save(ar, ser20::make_nvp("density", obj.density));
    try_save(ar, ser20::make_nvp("max_slope", obj.max_slope));
    // Changes here should be reflected in ex::get_format_version<foliage_type>() in asset_extensions.h
}
SAVE_INSTANTIATE(foliage_type, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_type, ser20::oarchive_binary_t);

LOAD(foliage_type)
{
    try_load(ar, ser20::make_nvp("mesh", obj.mesh_asset));
    try_load(ar, ser20::make_nvp("materials", obj.materials));
    try_load(ar, ser20::make_nvp("lod_screen_sizes", obj.lod_screen_sizes));
    try_load(ar, ser20::make_nvp("cull_screen_size", obj.cull_screen_size));
    try_load(ar, ser20::make_nvp("fade_width", obj.fade_width));
    try_load(ar, ser20::make_nvp("max_distance", obj.max_distance));
    try_load(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_load(ar, ser20::make_nvp("shadow_distance", obj.shadow_distance));
    try_load(ar, ser20::make_nvp("scale_range", obj.scale_range));
    try_load(ar, ser20::make_nvp("random_yaw", obj.random_yaw));
    try_load(ar, ser20::make_nvp("align_to_normal", obj.align_to_normal));
    try_load(ar, ser20::make_nvp("sink", obj.sink));
    try_load(ar, ser20::make_nvp("min_spacing", obj.min_spacing));
    try_load(ar, ser20::make_nvp("density", obj.density));
    try_load(ar, ser20::make_nvp("max_slope", obj.max_slope));
}
LOAD_INSTANTIATE(foliage_type, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_type, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const foliage_type::sptr& obj)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("foliage_type", *obj));
    }
}

void save_to_file_bin(const std::string& absolute_path, const foliage_type::sptr& obj)
{
    write_compiled_file(absolute_path, "foliage_type", *obj);
}

void load_from_file(const std::string& absolute_path, foliage_type::sptr& obj)
{
    fs::file_istream input(absolute_path);
    if(!input.is_open())
    {
        return;
    }
    auto ar = ser20::create_iarchive_associative(input);
    try_load(ar, ser20::make_nvp("foliage_type", *obj));
}

void load_from_file_bin(const std::string& absolute_path, foliage_type::sptr& obj)
{
    load_compiled_file(absolute_path, "foliage_type", *obj);
}

// An instance is a row of its six words: the 24 bytes the GPU reads (foliage_instance.sh).
SAVE(foliage_instance)
{
    uint32_t words[6] = {};
    static_assert(sizeof(words) == sizeof(foliage_instance));
    std::memcpy(words, &obj, sizeof(words));
    try_save(ar, ser20::make_nvp("w0", words[0]));
    try_save(ar, ser20::make_nvp("w1", words[1]));
    try_save(ar, ser20::make_nvp("w2", words[2]));
    try_save(ar, ser20::make_nvp("w3", words[3]));
    try_save(ar, ser20::make_nvp("w4", words[4]));
    try_save(ar, ser20::make_nvp("w5", words[5]));
}
SAVE_INSTANTIATE(foliage_instance, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_instance, ser20::oarchive_binary_t);

LOAD(foliage_instance)
{
    uint32_t words[6] = {};
    std::memcpy(words, &obj, sizeof(words));
    try_load(ar, ser20::make_nvp("w0", words[0]));
    try_load(ar, ser20::make_nvp("w1", words[1]));
    try_load(ar, ser20::make_nvp("w2", words[2]));
    try_load(ar, ser20::make_nvp("w3", words[3]));
    try_load(ar, ser20::make_nvp("w4", words[4]));
    try_load(ar, ser20::make_nvp("w5", words[5]));
    std::memcpy(&obj, words, sizeof(words));
}
LOAD_INSTANTIATE(foliage_instance, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_instance, ser20::iarchive_binary_t);

SAVE(foliage_cell)
{
    try_save(ar, ser20::make_nvp("x", obj.x));
    try_save(ar, ser20::make_nvp("z", obj.z));
    try_save(ar, ser20::make_nvp("box_min", obj.box_min));
    try_save(ar, ser20::make_nvp("box_size", obj.box_size));
    try_save(ar, ser20::make_nvp("instances", serialization::packed(obj.instances)));
}
SAVE_INSTANTIATE(foliage_cell, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_cell, ser20::oarchive_binary_t);

LOAD(foliage_cell)
{
    try_load(ar, ser20::make_nvp("x", obj.x));
    try_load(ar, ser20::make_nvp("z", obj.z));
    try_load(ar, ser20::make_nvp("box_min", obj.box_min));
    try_load(ar, ser20::make_nvp("box_size", obj.box_size));
    try_load(ar, ser20::make_nvp("instances", serialization::packed(obj.instances)));
}
LOAD_INSTANTIATE(foliage_cell, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_cell, ser20::iarchive_binary_t);

SAVE(foliage_store)
{
    try_save(ar, ser20::make_nvp("cell_size", obj.get_cell_size()));
    try_save(ar, ser20::make_nvp("next_id", obj.get_next_id()));
    try_save(ar, ser20::make_nvp("cells", const_cast<foliage_store&>(obj).get_cells_for_serialization()));
    // Changes here should be reflected in ex::get_format_version<foliage_store>() in asset_extensions.h
}
SAVE_INSTANTIATE(foliage_store, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_store, ser20::oarchive_binary_t);

LOAD(foliage_store)
{
    float cell_size = obj.get_cell_size();
    uint32_t next_id = obj.get_next_id();
    try_load(ar, ser20::make_nvp("cell_size", cell_size));
    try_load(ar, ser20::make_nvp("next_id", next_id));
    try_load(ar, ser20::make_nvp("cells", obj.get_cells_for_serialization()));
    obj.set_loaded_cell_size(cell_size > 0.0f ? cell_size : foliage_store::DEFAULT_CELL_SIZE);
    obj.set_next_id(next_id);
    obj.rebuild_index();
}
LOAD_INSTANTIATE(foliage_store, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_store, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const foliage_store::sptr& obj)
{
    write_compiled_file(absolute_path, "foliage_store", *obj);
}

void save_to_file_bin(const std::string& absolute_path, const foliage_store::sptr& obj)
{
    write_compiled_file(absolute_path, "foliage_store", *obj);
}

void load_from_file(const std::string& absolute_path, foliage_store::sptr& obj)
{
    load_compiled_file(absolute_path, "foliage_store", *obj);
}

void load_from_file_bin(const std::string& absolute_path, foliage_store::sptr& obj)
{
    load_compiled_file(absolute_path, "foliage_store", *obj);
}

} // namespace unravel
