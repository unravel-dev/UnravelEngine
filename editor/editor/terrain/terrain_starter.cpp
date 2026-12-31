#include "terrain_starter.h"

#include <editor/assets/asset_actions.h>

#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/scene.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/assets/asset_importer_meta.hpp>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/material_graph/material_graph_library.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <filesystem/filesystem.h>
#include <logging/logging.h>

#include <array>

namespace unravel
{

namespace
{
/// Where the editor keeps the starter files, outside its data folder so it never imports them itself.
constexpr const char* STARTER_SOURCE_FOLDER = "editor:/starter/terrain";
/// Where a project gets them.
constexpr const char* STARTER_PROJECT_FOLDER = "app:/data/Terrain/Starter";
constexpr const char* STARTER_MATERIAL_NAME = "Terrain.mat";

/// A starter layer: its files' name and how it looks.
struct starter_layer
{
    const char* name;
    /// The metres one repeat of its textures covers.
    float size;
    float roughness;
};

constexpr std::array<starter_layer, 4> STARTER_LAYERS = {{
    {"Grass", 4.0f, 0.9f},
    {"Dirt", 3.0f, 0.85f},
    {"Rock", 6.0f, 0.8f},
    {"Snow", 5.0f, 0.6f},
}};

/**
 * @brief Copies the starter texture @p file_name into the project with import settings for its use: colour in sRGB, or
 * a normal map with its green channel up. The settings are written before the file, so the first compile uses them.
 * Nothing happens when the project already has the file.
 */
auto copy_starter_texture(asset_manager& am, const std::string& file_name, bool is_normal_map) -> bool
{
    const fs::path target = fs::resolve_protocol(std::string(STARTER_PROJECT_FOLDER) + "/" + file_name);
    fs::error_code ec;
    if(fs::exists(target, ec))
    {
        return true;
    }
    const fs::path source = fs::resolve_protocol(std::string(STARTER_SOURCE_FOLDER) + "/" + file_name);
    if(!fs::exists(source, ec))
    {
        APPLOG_ERROR("The terrain starter texture {} is missing from the editor's files.", source.generic_string());
        return false;
    }
    fs::create_directories(target.parent_path(), ec);
    asset_meta meta = am.generate_metadata(fs::convert_to_protocol(target));
    // A file deleted and made again keeps the id the database holds for its path.
    const auto known = am.get_metadata_for_path(target);
    if(!known.meta.uid.is_nil())
    {
        meta.uid = known.meta.uid;
    }
    auto importer = std::make_shared<texture_importer_meta>();
    if(is_normal_map)
    {
        importer->type = texture_importer_meta::texture_type::normal_map;
        importer->colorspace = texture_importer_meta::color_space::linear;
        importer->normal_y = texture_importer_meta::normal_direction::up;
    }
    else
    {
        importer->colorspace = texture_importer_meta::color_space::srgb;
    }
    meta.importer = importer;
    meta.uid = am.add_asset_info_for_path(target, meta, true);
    fs::path meta_path = target;
    meta_path += ex::get_meta_format();
    asset_writer::atomic_write_file(meta_path,
                                    [&](const fs::path& temp)
                                    {
                                        save_to_file(temp.string(), meta);
                                    },
                                    ec);
    if(ec)
    {
        APPLOG_ERROR("The import settings of {} could not be written: {}.", target.generic_string(), ec.message());
        return false;
    }
    // Copied beside it and moved in: the watcher never compiles a half-copied file.
    asset_writer::atomic_write_file(target,
                                    [&](const fs::path& temp)
                                    {
                                        fs::error_code copy_ec;
                                        fs::copy_file(source, temp, fs::copy_options::overwrite_existing, copy_ec);
                                    },
                                    ec);
    if(ec)
    {
        APPLOG_ERROR("The terrain starter texture {} could not be copied: {}.", target.generic_string(), ec.message());
        return false;
    }
    return true;
}

/// The graph of the starter material: the terrain's layers into the surface.
auto make_starter_terrain_graph() -> material_graph
{
    material_graph graph;
    ensure_material_graph_output(graph);
    auto& layers = graph.nodes.emplace_back();
    layers.id = "layers";
    layers.type = "terrain_layers";
    auto& output = graph.nodes[size_t(find_material_graph_node(graph, "output"))];
    get_or_add_material_graph_input(output, MATERIAL_ATTRIBUTES_PIN, {}).link = "layers";
    return graph;
}

/// The project's starter material, made the first time it is asked for.
auto get_starter_material(rtti::context& ctx) -> asset_handle<material>
{
    auto& am = ctx.get_cached<asset_manager>();
    const std::string key = std::string(STARTER_PROJECT_FOLDER) + "/" + STARTER_MATERIAL_NAME;
    fs::error_code ec;
    if(fs::exists(fs::resolve_protocol(key), ec))
    {
        return am.get_asset<material>(key);
    }
    return asset_actions::create_material_graph(ctx, fs::resolve_protocol(key), make_starter_terrain_graph());
}

/// The starter layers, their textures copied into the project when it has none of them yet.
auto get_starter_layers(rtti::context& ctx) -> std::vector<terrain_layer>
{
    auto& am = ctx.get_cached<asset_manager>();
    std::vector<terrain_layer> layers;
    for(const auto& starter : STARTER_LAYERS)
    {
        const std::string albedo_name = std::string(starter.name) + "_albedo.png";
        const std::string normal_name = std::string(starter.name) + "_normal.png";
        const bool has_albedo = copy_starter_texture(am, albedo_name, false);
        const bool has_normal = copy_starter_texture(am, normal_name, true);
        terrain_layer layer;
        layer.name = starter.name;
        layer.size = starter.size;
        layer.roughness = starter.roughness;
        // Deferred: the terrain reads the textures' compiled files itself, once the watcher has compiled them.
        if(has_albedo)
        {
            layer.albedo = am.get_asset<gfx::texture>(std::string(STARTER_PROJECT_FOLDER) + "/" + albedo_name,
                                                      load_flags::standard,
                                                      load_mode::deferred);
        }
        if(has_normal)
        {
            layer.normal = am.get_asset<gfx::texture>(std::string(STARTER_PROJECT_FOLDER) + "/" + normal_name,
                                                      load_flags::standard,
                                                      load_mode::deferred);
        }
        layers.push_back(std::move(layer));
    }
    return layers;
}
} // namespace

auto create_starter_terrain(rtti::context& ctx, scene& scn, const math::vec3& position) -> entt::handle
{
    auto terrain = defaults::create_terrain(ctx, scn, position);
    auto& component = terrain.get<terrain_component>();
    if(auto material = get_starter_material(ctx))
    {
        component.set_material(material);
    }
    component.set_layers(get_starter_layers(ctx));
    return terrain;
}

} // namespace unravel
