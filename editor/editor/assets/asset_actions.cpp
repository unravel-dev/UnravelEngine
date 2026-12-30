#include "asset_actions.h"
#include "import_settings_edit.h"

#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/ecs/prefab.h>
#include <engine/play_mode.h>
#include <engine/assets/impl/asset_writer.h>
#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/asset_manifest.h>
#include <engine/meta/rendering/render_texture.hpp>
#include <asset_compiler/generated_asset.h>
#include <asset_compiler/script_source_types.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/physics/physics_material.hpp>
#include <engine/meta/animation/animation_controller.hpp>
#include <engine/meta/rendering/graph_material.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/meta/rendering/material_graph.hpp>
#include <engine/physics/physics_material.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/meta/physics/destructible.hpp>
#include <engine/rendering/mesh.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph_library.h>
#include <engine/rendering/material_graph/material_graph_texture_use.h>
#include <engine/rendering/material_graph/standard_material.h>
#include <engine/scripting/script.h>
#include <editor/editing/editor_actions.h>
#include <editor/foliage/foliage_impostor_baker.h>
#include <editor/editing/thumbnail_manager.h>

#include <filesystem/watcher.h>
#include <logging/logging.h>
#include <string_utils/utils.h>

#include <hpp/string_view.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace unravel::asset_actions
{

namespace
{
constexpr hpp::string_view PROJECT_PROTOCOL = "app:/";
constexpr hpp::string_view PROJECT_DATA_FOLDER_NAME = "data";
/// Where the Destructibles of models outside the project go.
constexpr const char* PROJECT_DESTRUCTIBLES_FOLDER = "app:/data/Destructibles";
constexpr hpp::string_view ENGINE_PROTOCOL = "engine:/";
} // namespace

void drop_compiled_document_manifest(const fs::path& source)
{
    const auto extension = source.extension().generic_string();
    if(!ex::is_format<prefab>(extension) && !ex::is_format<scene_prefab>(extension))
    {
        return;
    }
    const auto key = fs::convert_to_protocol(source).generic_string();
    fs::error_code err;
    fs::remove(asset_compiler::get_manifest_path(asset_reader::resolve_compiled_path(key)), err);
}

auto is_project_asset(const std::string& key) -> bool
{
    const hpp::string_view view(key);
    if(!view.starts_with(PROJECT_PROTOCOL))
    {
        return false;
    }
    // The first folder under app:/ is the data folder, and no ".." leads out of it.
    bool is_in_data = false;
    bool is_first_folder = true;
    for(size_t start = PROJECT_PROTOCOL.size(); start <= view.size();)
    {
        const size_t end = std::min(view.find('/', start), view.size());
        const hpp::string_view segment = view.substr(start, end - start);
        if(segment == "..")
        {
            return false;
        }
        if(!segment.empty() && segment != "." && std::exchange(is_first_folder, false))
        {
            is_in_data = segment == PROJECT_DATA_FOLDER_NAME;
        }
        start = end + 1;
    }
    return is_in_data;
}

auto get_asset_shipper(const std::string& key) -> std::string
{
    if(is_project_asset(key))
    {
        return {};
    }
    return hpp::string_view(key).starts_with(ENGINE_PROTOCOL) ? "the engine" : "the editor";
}

auto get_shipped_asset_note(const std::string& key) -> std::string
{
    const std::string shipper = get_asset_shipper(key);
    if(shipper.empty())
    {
        return {};
    }
    return fs::path(key).filename().string() + " ships with " + shipper + ", so it is not changed here.";
}

auto create_animation_controller(rtti::context& ctx, const fs::path& absolute_path)
    -> asset_handle<animation_controller>
{
    auto& am = ctx.get_cached<asset_manager>();
    auto key = fs::convert_to_protocol(absolute_path).generic_string();

    auto controller = std::make_shared<animation_controller>();
    auto& layer = controller->layers.emplace_back();
    layer.name = "Base";
    auto& state = layer.states.emplace_back();
    state.name = "Idle";
    layer.default_state = state.name;

    auto handle = am.get_asset_from_instance<animation_controller>(key, controller);
    if(!handle || !asset_writer::atomic_save_to_file(handle.id(), handle))
    {
        return {};
    }
    return handle;
}

auto create_physics_material(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<physics_material>
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto key = fs::convert_to_protocol(absolute_path).generic_string();
    auto handle = am.get_asset_from_instance<physics_material>(key, std::make_shared<physics_material>());
    if(!handle || !asset_writer::atomic_save_to_file(handle.id(), handle))
    {
        return {};
    }
    return handle;
}

auto create_foliage_type(rtti::context& ctx, const fs::path& absolute_path, const asset_handle<mesh>& mesh) -> asset_handle<foliage_type>
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto key = fs::convert_to_protocol(absolute_path).generic_string();
    auto type = std::make_shared<foliage_type>();
    type->mesh_asset = mesh;
    auto handle = am.get_asset_from_instance<foliage_type>(key, type);
    if(!handle || !save_foliage_type(ctx, handle))
    {
        return {};
    }
    return handle;
}

auto save_foliage_type(rtti::context& ctx, const asset_handle<foliage_type>& type) -> bool
{
    if(!type || !asset_writer::atomic_save_to_file(type.id(), type))
    {
        return false;
    }
    use_foliage_import_settings(ctx, *type.get());
    // A type whose impostor shows what it drew before is baked again. While its mesh loads nothing tells: the bake
    // waits for the mesh, and one that comes out the same writes no file.
    const auto& definition = *type.get();
    auto mesh_ptr = definition.mesh_asset ? definition.mesh_asset.try_get() : nullptr;
    const bool is_mesh_loaded = mesh_ptr && !asset_handle<mesh>::is_empty(mesh_ptr);
    const bool is_current =
        is_mesh_loaded && has_current_foliage_impostor(definition, mesh_ptr->get_bounds(), mesh_ptr->get_canopy_normals());
    if(definition.use_impostor && !is_current && ctx.has<foliage_impostor_baker>())
    {
        ctx.get_cached<foliage_impostor_baker>().request(type);
    }
    return true;
}

auto use_foliage_import_settings(rtti::context& ctx, const foliage_type& type) -> bool
{
    bool is_changed = type.mesh_asset && use_preserve_area(ctx, type.mesh_asset);
    for(const auto& drawn : get_foliage_type_materials(type))
    {
        is_changed = use_alpha_coverage(ctx, drawn) || is_changed;
    }
    return is_changed;
}

auto get_foliage_type_materials(const foliage_type& type) -> std::vector<asset_handle<material>>
{
    auto mesh_ptr = type.mesh_asset ? type.mesh_asset.try_get() : nullptr;
    const bool is_mesh_loaded = mesh_ptr && !asset_handle<mesh>::is_empty(mesh_ptr);
    const auto imported = is_mesh_loaded ? mesh_ptr->get_imported_materials() : std::vector<asset_handle<material>>{};
    std::vector<asset_handle<material>> drawn(std::max(imported.size(), type.materials.size()));
    for(size_t slot = 0; slot < drawn.size(); ++slot)
    {
        drawn[slot] = get_foliage_slot_material(type, imported, slot);
    }
    return drawn;
}

namespace
{
/// The value @p graph's Opacity Mask clips below: its Surface Output's own while unlinked, else the pin's default.
auto get_opacity_mask_clip(const graph_material& graph) -> float
{
    const auto* output_def = find_material_node_def(MATERIAL_GRAPH_OUTPUT_TYPE);
    const auto* clip_def = output_def != nullptr ? find_material_pin_def(output_def->inputs, MATERIAL_OPACITY_MASK_CLIP_PIN) : nullptr;
    float clip = clip_def != nullptr ? clip_def->default_value.x : 0.5f;
    const auto& nodes = graph.get_graph().nodes;
    const int output = find_material_graph_output(graph.get_graph());
    const auto* input = output >= 0 ? find_material_graph_input(nodes[size_t(output)], MATERIAL_OPACITY_MASK_CLIP_PIN) : nullptr;
    if(input != nullptr && input->link.empty())
    {
        clip = input->value.x;
    }
    return clip;
}
} // namespace

auto use_alpha_coverage(rtti::context& ctx, const asset_handle<material>& drawn) -> bool
{
    auto loaded = drawn ? drawn.get() : nullptr;
    const auto* graph = loaded ? loaded->safe_cast<graph_material>() : nullptr;
    if(graph == nullptr)
    {
        return false;
    }
    auto& am = ctx.get_cached<asset_manager>();
    // The mips keep the share of texels that pass the clip the material tests against.
    const float clip = get_opacity_mask_clip(*graph);
    bool is_changed = false;
    for(const auto& texture : graph->get_coverage_textures())
    {
        const auto entry = am.get_metadata(texture.uid());
        const auto* importer = entry.meta.importer ? entry.meta.importer->safe_cast<texture_importer_meta>() : nullptr;
        const bool is_set = importer != nullptr && importer->keep_alpha_coverage && importer->alpha_cutoff == clip;
        if(importer == nullptr || is_set || !importer->generate_mipmaps || !is_project_asset(entry.location))
        {
            continue;
        }
        std::string error;
        is_changed = edit_import_settings<texture_importer_meta>(ctx,
                                                                 entry.location,
                                                                 error,
                                                                 [clip](texture_importer_meta& edited)
                                                                 {
                                                                     edited.keep_alpha_coverage = true;
                                                                     edited.alpha_cutoff = clip;
                                                                 }) ||
                     is_changed;
    }
    return is_changed;
}

auto is_color_space_undecided(rtti::context& ctx, const asset_handle<gfx::texture>& texture) -> bool
{
    if(!texture)
    {
        return false;
    }
    const auto entry = ctx.get_cached<asset_manager>().get_metadata(texture.uid());
    const auto* importer = entry.meta.importer ? entry.meta.importer->safe_cast<texture_importer_meta>() : nullptr;
    return importer != nullptr && is_project_asset(entry.location) &&
           asset_compiler::is_color_space_undecided(*importer, entry.location);
}

auto use_srgb_color_space(rtti::context& ctx, const asset_handle<gfx::texture>& texture) -> bool
{
    if(!is_color_space_undecided(ctx, texture))
    {
        return false;
    }
    const auto key = ctx.get_cached<asset_manager>().get_metadata(texture.uid()).location;
    std::string error;
    const bool is_set = edit_import_settings<texture_importer_meta>(ctx,
                                                                    key,
                                                                    error,
                                                                    [](texture_importer_meta& importer)
                                                                    {
                                                                        importer.colorspace = texture_importer_meta::color_space::srgb;
                                                                    });
    if(!is_set)
    {
        APPLOG_ERROR("The Color Space of {} could not be set to sRGB. {}", key, error);
        return false;
    }
    APPLOG_INFO("The Color Space of {} is now sRGB, since it is shown as a color.", key);
    return true;
}

namespace
{
/// The textures @p graph shows as colors.
auto get_color_textures(const material_graph& graph) -> std::vector<asset_handle<gfx::texture>>
{
    std::vector<asset_handle<gfx::texture>> textures;
    for(const auto& node_id : find_material_graph_color_textures(graph))
    {
        textures.push_back(graph.nodes[size_t(find_material_graph_node(graph, node_id))].texture);
    }
    return textures;
}
} // namespace

void use_srgb_for_new_color_textures(rtti::context& ctx, const material_graph& before, const material_graph& after)
{
    std::set<std::string> known;
    for(const auto& texture : get_color_textures(before))
    {
        known.insert(hpp::to_string(texture.uid()));
    }
    for(const auto& texture : get_color_textures(after))
    {
        if(known.insert(hpp::to_string(texture.uid())).second)
        {
            use_srgb_color_space(ctx, texture);
        }
    }
}

auto load_saved_material_graph(const asset_handle<material>& asset) -> material_graph
{
    material::sptr saved;
    try
    {
        load_from_file(resolve_asset_source_path(asset.id()).string(), saved);
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("The file of {} could not be read: {}.", asset.id(), e.what());
    }
    const auto* graph = saved ? saved->safe_cast<graph_material>() : nullptr;
    return graph != nullptr ? graph->get_graph() : asset.get()->safe_cast<graph_material>()->get_graph();
}

void use_srgb_for_scene_texture(rtti::context& ctx, const asset_handle<gfx::texture>& texture)
{
    if(!ctx.get_cached<play_mode>().is_active())
    {
        use_srgb_color_space(ctx, texture);
    }
}

void use_srgb_for_new_color_textures(rtti::context& ctx, const material_instance& before, const material_instance& after)
{
    const auto shared = after.get_shared_material().try_get();
    const auto* graph = shared ? shared->safe_cast<graph_material>() : nullptr;
    if(graph == nullptr || after.get_graph_texture_overrides().empty())
    {
        return;
    }
    const auto colors = find_material_graph_color_textures(graph->get_graph());
    for(const auto& entry : after.get_graph_texture_overrides())
    {
        const auto* node = graph->find_texture(entry.name);
        const bool is_color = node != nullptr && std::find(colors.begin(), colors.end(), node->node_id) != colors.end();
        if(is_color && before.get_graph_texture(entry.name).uid() != entry.texture.uid())
        {
            use_srgb_for_scene_texture(ctx, entry.texture);
        }
    }
}

auto use_preserve_area(rtti::context& ctx, const asset_handle<mesh>& mesh) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto entry = am.get_metadata(mesh.uid());
    const auto* importer = entry.meta.importer ? entry.meta.importer->safe_cast<mesh_importer_meta>() : nullptr;
    const bool is_set = importer != nullptr && importer->model.generate_lods && importer->model.lod_preserve_area;
    if(importer == nullptr || is_set || !is_project_asset(entry.location))
    {
        return false;
    }
    std::string error;
    return edit_import_settings<mesh_importer_meta>(ctx,
                                                    entry.location,
                                                    error,
                                                    [](mesh_importer_meta& edited)
                                                    {
                                                        edited.model.generate_lods = true;
                                                        edited.model.lod_preserve_area = true;
                                                    });
}

auto create_foliage_store(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<foliage_store>
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto key = fs::convert_to_protocol(absolute_path).generic_string();
    auto handle = am.get_asset_from_instance<foliage_store>(key, std::make_shared<foliage_store>());
    if(!handle || !asset_writer::atomic_save_to_file(handle.id(), handle))
    {
        return {};
    }
    return handle;
}

auto create_destructible(rtti::context& ctx,
                         const fs::path& absolute_path,
                         const asset_handle<mesh>& model,
                         const math::vec3& cut_scale) -> asset_handle<destructible>
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto key = fs::convert_to_protocol(absolute_path).generic_string();
    auto asset = std::make_shared<destructible>();
    asset->recipe.source = model;
    asset->recipe.cut_scale = cut_scale;
    auto handle = am.get_asset_from_instance<destructible>(key, asset);
    if(!handle || !asset_writer::atomic_save_to_file(handle.id(), handle))
    {
        return {};
    }
    return handle;
}

auto get_destructible_path_for_model(const fs::path& model_path) -> fs::path
{
    const auto directory = model_path.parent_path();
    const auto stem = model_path.stem().string() + " Destructible";
    const auto extension = ex::get_format<destructible>();
    const auto path = directory / (stem + extension);
    fs::error_code ec;
    return fs::exists(path, ec) ? get_free_copy_path(directory, stem, extension) : path;
}

namespace destructible_for_model_detail
{
/// The name a Destructible of a model drawn at @p scale gets after the model's: the scale when it is not 1.
auto get_scale_suffix(const math::vec3& scale) -> std::string
{
    if(math::all(math::epsilonEqual(scale, math::vec3(1.0f), 1e-3f)))
    {
        return {};
    }
    return fmt::format(" {:g}x{:g}x{:g}", scale.x, scale.y, scale.z);
}

/// Whether @p asset cuts @p model for @p scale.
auto cuts_model_at(const destructible& asset, const asset_handle<mesh>& model, const math::vec3& scale) -> bool
{
    return asset.recipe.source.refers_to_same(model) &&
           math::all(math::epsilonEqual(asset.recipe.cut_scale, scale, 1e-3f * math::max(scale, math::vec3(1.0f))));
}
} // namespace destructible_for_model_detail

auto round_destructible_cut_scale(const math::vec3& scale) -> math::vec3
{
    return math::round(math::abs(scale) * 100.0f) / 100.0f;
}

auto get_or_create_destructible_for_model(rtti::context& ctx,
                                          const asset_handle<mesh>& model,
                                          const math::vec3& cut_scale) -> asset_handle<destructible>
{
    namespace detail = destructible_for_model_detail;
    const math::vec3 scale = round_destructible_cut_scale(cut_scale);
    const fs::path model_key(model.id());
    const auto folder = is_project_asset(model.id()) ? fs::resolve_protocol(model_key).parent_path()
                                                     : fs::resolve_protocol(PROJECT_DESTRUCTIBLES_FOLDER);
    const auto stem = model_key.stem().string() + detail::get_scale_suffix(scale);
    const auto named_path = folder / (stem + " Destructible" + ex::get_format<destructible>());
    fs::error_code ec;
    if(fs::exists(named_path, ec))
    {
        auto& am = ctx.get_cached<asset_manager>();
        auto named = am.get_asset<destructible>(fs::convert_to_protocol(named_path).generic_string());
        const auto loaded = named ? named.get() : nullptr;
        if(loaded && !asset_handle<destructible>::is_empty(loaded) && detail::cuts_model_at(*loaded, model, scale))
        {
            return named;
        }
    }
    fs::create_directories(folder, ec);
    const auto path = get_destructible_path_for_model(folder / (stem + model_key.extension().string()));
    return create_destructible(ctx, path, model, scale);
}

auto create_material(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<material>
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto key = fs::convert_to_protocol(absolute_path).generic_string();
    auto handle = am.get_asset_from_instance<material>(key, make_standard_material({}));
    if(!handle || !asset_writer::atomic_save_to_file(handle.id(), handle))
    {
        return {};
    }
    return handle;
}

namespace
{
/// The graph of Create > Material Graph: the surface's three main values as parameters, laid out on first open.
constexpr const char* STARTER_MATERIAL_GRAPH = R"({"material_graph": {"nodes": [
    {"id": "output", "type": "surface_output", "inputs": [
        {"pin": "base_color", "link": "base_color.rgb"},
        {"pin": "metallic", "link": "metallic"},
        {"pin": "roughness", "link": "roughness"}]},
    {"id": "base_color", "type": "color_parameter", "inputs": [{"pin": "value", "value": [0.8, 0.8, 0.8, 1.0]}]},
    {"id": "metallic", "type": "scalar_parameter", "inputs": [{"pin": "value", "value": [0.0]}]},
    {"id": "roughness", "type": "scalar_parameter", "inputs": [{"pin": "value", "value": [0.5]}]}
]}})";
/// A new decal material: a colour map tinted into Base Color, its alpha times Opacity into Opacity, and a normal map and
/// a roughness ready to link.
constexpr const char* STARTER_DECAL_MATERIAL_GRAPH = R"({"material_graph": {"nodes": [
    {"id": "output", "type": "decal_output", "inputs": [
        {"pin": "base_color", "link": "tinted"},
        {"pin": "opacity", "link": "faded"}]},
    {"id": "color_map", "type": "texture_sample", "settings": [{"name": "name", "value": "Color Map"}]},
    {"id": "tint", "type": "color_parameter", "inputs": [{"pin": "value", "value": [1.0, 1.0, 1.0, 1.0]}],
     "settings": [{"name": "name", "value": "Tint"}]},
    {"id": "tinted", "type": "multiply", "inputs": [{"pin": "a", "link": "color_map.rgb"}, {"pin": "b", "link": "tint.rgb"}]},
    {"id": "opacity", "type": "scalar_parameter", "inputs": [{"pin": "value", "value": [1.0]}],
     "settings": [{"name": "name", "value": "Opacity"}, {"name": "slider_min", "value": "0"}, {"name": "slider_max", "value": "1"}]},
    {"id": "faded", "type": "multiply", "inputs": [{"pin": "a", "link": "color_map.a"}, {"pin": "b", "link": "opacity"}]},
    {"id": "normal_map", "type": "normal_map", "settings": [{"name": "name", "value": "Normal Map"}]},
    {"id": "roughness", "type": "scalar_parameter", "inputs": [{"pin": "value", "value": [0.5]}],
     "settings": [{"name": "name", "value": "Roughness"}]}
], "comments": [
    {"text": "Pick the Color Map in its node's Details. Link Normal Map into Normal, or Roughness into Roughness, and the decal changes those too: an unlinked channel is left as the surface has it."}
]}})";
/// A new post-process material: the scene's colour tinted, its strength a parameter.
constexpr const char* STARTER_POST_PROCESS_MATERIAL_GRAPH = R"({"material_graph": {"nodes": [
    {"id": "output", "type": "post_process_output", "inputs": [
        {"pin": "color", "link": "tinted"},
        {"pin": "opacity", "link": "strength"}]},
    {"id": "scene", "type": "scene_texture", "settings": [{"name": "source", "value": "scene_color"}]},
    {"id": "tint", "type": "color_parameter", "inputs": [{"pin": "value", "value": [1.0, 0.85, 0.7, 1.0]}],
     "settings": [{"name": "name", "value": "Tint"}]},
    {"id": "tinted", "type": "multiply", "inputs": [{"pin": "a", "link": "scene.rgb"}, {"pin": "b", "link": "tint.rgb"}]},
    {"id": "strength", "type": "scalar_parameter", "inputs": [{"pin": "value", "value": [1.0]}],
     "settings": [{"name": "name", "value": "Strength"}, {"name": "slider_min", "value": "0"}, {"name": "slider_max", "value": "1"}]}
], "comments": [
    {"text": "Scene Texture reads the view: its colour, depth and G-buffer. The output's Location says where in the frame the material runs."}
]}})";
/// A new material function: one input passed to one output, as the window lays them out.
constexpr const char* STARTER_MATERIAL_FUNCTION = R"({"material_graph": {"nodes": [
    {"id": "value", "type": "function_input", "settings": [{"name": "name", "value": "Value"}, {"name": "type", "value": "vec3"}]},
    {"id": "result", "type": "function_output", "inputs": [{"pin": "in", "link": "value"}], "settings": [{"name": "name", "value": "Result"}]}
]}})";
} // namespace

auto make_starter_material_function() -> material_graph
{
    material_graph graph;
    if(!load_from_string(STARTER_MATERIAL_FUNCTION, graph))
    {
        graph = {};
    }
    return graph;
}

auto create_material_function(const fs::path& absolute_path, const material_graph& graph) -> bool
{
    return save_to_file(absolute_path.string(), graph);
}

auto make_starter_material_graph() -> material_graph
{
    material_graph graph;
    if(!load_from_string(STARTER_MATERIAL_GRAPH, graph))
    {
        ensure_material_graph_output(graph);
    }
    return graph;
}

auto make_starter_material_graph(material_domain domain) -> material_graph
{
    const char* text = domain == material_domain::decal          ? STARTER_DECAL_MATERIAL_GRAPH
                       : domain == material_domain::post_process ? STARTER_POST_PROCESS_MATERIAL_GRAPH
                                                                 : STARTER_MATERIAL_GRAPH;
    material_graph graph;
    if(!load_from_string(text, graph))
    {
        graph = {};
    }
    set_material_graph_domain(graph, domain);
    return graph;
}

auto create_material_graph(rtti::context& ctx, const fs::path& absolute_path, const material_graph& graph)
    -> asset_handle<material>
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto key = fs::convert_to_protocol(absolute_path).generic_string();
    if(!is_project_asset(key))
    {
        APPLOG_ERROR("{} is outside the project's data folder, so no material was made there.", key);
        return {};
    }
    // A material made in a folder that does not exist yet makes the folder.
    fs::error_code ec;
    fs::create_directories(absolute_path.parent_path(), ec);
    auto mat = std::make_shared<graph_material>();
    mat->set_graph(graph);
    auto handle = am.get_asset_from_instance<material>(key, mat);
    if(!handle)
    {
        return {};
    }
    // The path holds a material already: the handle is that one's, not the new object's, and its file takes the
    // graph. Asked of the loaded handle, as that material may still load.
    if(handle.get() != mat)
    {
        return save_material_graph(ctx, handle, graph) ? handle : asset_handle<material>{};
    }
    if(!asset_writer::atomic_save_to_file(handle.id(), handle))
    {
        return {};
    }
    return handle;
}

namespace
{
/// Writes @p mat to the file of material @p asset and regenerates its thumbnail; false when it cannot be written.
auto write_material_file(rtti::context& ctx, const asset_handle<material>& asset, const std::shared_ptr<material>& mat) -> bool
{
    if(!asset_writer::atomic_save_to_file(asset.id(), mat))
    {
        return false;
    }
    if(ctx.has<thumbnail_manager>())
    {
        ctx.get_cached<thumbnail_manager>().regenerate_thumbnail(asset.uid());
    }
    return true;
}
} // namespace

auto save_material_graph(rtti::context& ctx, const asset_handle<material>& asset, const material_graph& graph)
    -> std::shared_ptr<material>
{
    if(!asset)
    {
        return {};
    }
    if(!is_project_asset(asset.id()))
    {
        APPLOG_ERROR("{} Its graph was not saved.", get_shipped_asset_note(asset.id()));
        return {};
    }
    // Written from a copy: the loaded material keeps drawing its graph with its shader until the recompile this
    // save starts reloads both, so the scene never binds the new graph's parameters over the old shader.
    const auto loaded = asset.try_get();
    std::shared_ptr<material> written;
    if(loaded && !asset_handle<material>::is_empty(loaded))
    {
        if(!loaded->is<graph_material>())
        {
            return {};
        }
        written = loaded->clone();
    }
    else
    {
        written = std::make_shared<graph_material>();
    }
    written->safe_cast<graph_material>()->set_graph(graph);
    if(!write_material_file(ctx, asset, written))
    {
        return {};
    }
    return written;
}

auto resolve_asset_source_path(const std::string& asset_key) -> fs::path
{
    return fs::absolute(fs::resolve_protocol(asset_key).string());
}

auto resolve_asset_source_path(const fs::path& path) -> fs::path
{
    if(fs::has_known_protocol(path))
    {
        return resolve_asset_source_path(path.generic_string());
    }
    return fs::absolute(path);
}

auto can_reimport(const fs::path& absolute_path) -> bool
{
    fs::error_code ec;
    if(!fs::exists(absolute_path, ec) || !fs::is_regular_file(absolute_path, ec))
    {
        return false;
    }

    const auto extension = absolute_path.extension().string();
    for(const auto& formats : ex::get_all_formats())
    {
        for(const auto& format : formats)
        {
            if(format == extension)
            {
                return true;
            }
        }
    }

    return false;
}

void reimport_path(const fs::path& absolute_path)
{
    const fs::path resolved = resolve_asset_source_path(absolute_path);
    fs::error_code ec;
    if(!fs::exists(resolved, ec) || !fs::is_regular_file(resolved, ec))
    {
        APPLOG_WARNING("Reimport skipped: '{}' is not a regular file", resolved.generic_string());
        return;
    }

    drop_compiled_document_manifest(resolved);
    fs::watcher::touch(resolved, false);
}

void reimport_key(const std::string& asset_key)
{
    reimport_path(resolve_asset_source_path(asset_key));
}

auto is_valid_csharp_identifier(const std::string& name) -> bool
{
    if(name.empty() || (std::isdigit(static_cast<unsigned char>(name.front())) != 0))
    {
        return false;
    }
    return std::all_of(name.begin(),
                       name.end(),
                       [](unsigned char c)
                       {
                           return std::isalnum(c) != 0 || c == '_';
                       });
}

namespace
{
auto report_error(std::string* error, const std::string& message) -> bool
{
    APPLOG_ERROR("{}", message);
    if(error)
    {
        *error = message;
    }
    return false;
}

auto copy_engine_template(const char* template_key, const fs::path& dst, std::string* error) -> bool
{
    fs::error_code ec;
    const auto source = fs::resolve_protocol(template_key);
    if(!fs::exists(source, ec))
    {
        return report_error(error, std::string("Template not found: ") + template_key);
    }
    const auto absolute = fs::absolute(dst);
    fs::create_directories(absolute.parent_path(), ec);
    ec.clear();
    if(!asset_writer::atomic_copy_file(source, absolute, ec) || ec)
    {
        return report_error(error,
                            "Copy failed: " + absolute.generic_string() + (ec ? " (" + ec.message() + ")" : ""));
    }
    return true;
}
} // namespace

auto read_text_file(const fs::path& path, std::string& out, std::string* error) -> bool
{
    std::ifstream input(path, std::ios::binary);
    if(!input.is_open())
    {
        if(error)
        {
            *error = "Failed to open file: " + path.generic_string();
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    out = buffer.str();
    return true;
}

auto write_text_file(const fs::path& dst, const std::string& content, std::string* error) -> bool
{
    fs::error_code err;
    const auto absolute = fs::absolute(dst);
    fs::create_directories(absolute.parent_path(), err);
    err.clear();

    try
    {
        asset_writer::atomic_write_file(
            absolute,
            [&](const fs::path& temp)
            {
                std::ofstream output(temp, std::ios::binary | std::ios::trunc);
                if(!output.is_open())
                {
                    throw std::runtime_error("Failed to open temp file for write: " + temp.generic_string());
                }
                output.write(content.data(), static_cast<std::streamsize>(content.size()));
                if(!output.good())
                {
                    throw std::runtime_error("Failed writing temp file: " + temp.generic_string());
                }
            },
            err);
    }
    catch(const std::exception& ex)
    {
        return report_error(error, ex.what());
    }

    if(err)
    {
        return report_error(error, "Atomic write failed: " + absolute.generic_string() + " (" + err.message() + ")");
    }
    return true;
}

auto create_render_texture(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<gfx::texture>
{
    const auto key = fs::convert_to_protocol(absolute_path).generic_string();
    const render_texture_desc desc{};
    if(!save_render_texture(key, desc))
    {
        return {};
    }
    auto texture = make_render_texture(desc);
    if(!texture)
    {
        return {};
    }
    return ctx.get_cached<asset_manager>().get_asset_from_instance<gfx::texture>(key, std::move(texture));
}

auto read_render_texture(const std::string& key) -> hpp::optional<render_texture_desc>
{
    render_texture_desc desc{};
    if(!load_from_file(fs::resolve_protocol(key).string(), desc))
    {
        return hpp::nullopt;
    }
    return desc;
}

auto save_render_texture(const std::string& key, const render_texture_desc& desc) -> bool
{
    return asset_writer::atomic_save_to_file(key, desc);
}

auto create_ui_document(const fs::path& dst, std::string* error) -> bool
{
    return copy_engine_template("engine:/data/ui/template.rhtml", dst, error);
}

auto create_style_sheet(const fs::path& dst, std::string* error) -> bool
{
    return copy_engine_template("engine:/data/ui/template.rcss", dst, error);
}

auto create_script_from_template(const fs::path& template_path, const fs::path& dst, std::string* error) -> bool
{
    std::string content;
    if(!read_text_file(template_path, content))
    {
        return report_error(error, "Script template not found: " + template_path.generic_string());
    }
    string_utils::alterable::replace(content, "#SCRIPTNAME#", dst.stem().string());
    return write_text_file(dst, content, error);
}

auto create_new_script(const fs::path& directory, const std::string& stem, std::string* error) -> fs::path
{
    const auto extension = ex::get_format<script>();
    fs::error_code ec;
    auto path = directory / (stem + extension);
    for(int number = 1; fs::exists(path, ec); ++number)
    {
        path = directory / (stem + std::to_string(number) + extension);
    }
    // The template lives outside the compiled scripts tree (.cs.in), so it never ends up in the engine assembly. It
    // is instantiated with the file stem as the class name: the file is valid, collision-free C# from the moment it
    // exists, since a recompile can start before anyone renames it.
    const auto template_path = fs::resolve_protocol("engine:/data/templates/TemplateComponent" + extension + ".in");
    if(!create_script_from_template(template_path, path, error))
    {
        return {};
    }
    return path;
}

auto get_free_copy_path(const fs::path& directory, const std::string& stem, const std::string& extension) -> fs::path
{
    int index = 0;
    fs::error_code ec;
    while(fs::exists(directory / (fmt::format("{} ({})", stem, index) + extension), ec))
    {
        ++index;
    }
    return directory / (fmt::format("{} ({})", stem, index) + extension);
}

auto sync_script_class_name(const fs::path& script_path, const std::string& old_stem, const std::string& new_stem) -> bool
{
    // Only plain identifiers can be class names (and only they are safe in the pattern below).
    if(!is_valid_csharp_identifier(old_stem) || !is_valid_csharp_identifier(new_stem))
    {
        return false;
    }
    std::string content;
    if(!read_text_file(script_path, content))
    {
        return false;
    }
    const std::regex identifier(fmt::format("\\b{}\\b", old_stem));
    return std::regex_search(content, identifier) &&
           write_text_file(script_path, std::regex_replace(content, identifier, new_stem));
}

auto rename_entry(const fs::path& from, const fs::path& to, std::string* error) -> bool
{
    fs::error_code ec;
    if(fs::exists(to, ec))
    {
        return report_error(error, "Already exists: " + to.generic_string());
    }
    fs::create_directories(to.parent_path(), ec);
    fs::rename(from, to, ec);
    if(ec)
    {
        return report_error(error, "Could not move " + from.generic_string() + " to " + to.generic_string() + ": " + ec.message());
    }
    if(to.extension().generic_string() == ex::get_format<script>() && from.stem() != to.stem())
    {
        sync_script_class_name(to, from.stem().string(), to.stem().string());
    }
    return true;
}

namespace
{
/**
 * @brief Copies one asset file with the import settings it has, under an id of the copy's own.
 *
 * The settings go first: the watcher imports the file with the .meta it finds beside it.
 * @param key The source's key, whose settings the asset database holds.
 */
auto copy_file_with_settings(asset_manager& am,
                             const std::string& key,
                             const fs::path& source,
                             const fs::path& target,
                             std::string* error) -> bool
{
    const std::string copy_key = fs::convert_to_protocol(target).generic_string();
    const fs::path copy_meta = asset_writer::resolve_meta_file_for_key(copy_key);
    fs::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    asset_meta meta = am.get_metadata_for_key(key).meta;
    const bool has_settings = !meta.uid.is_nil();
    if(has_settings)
    {
        meta.uid = am.generate_metadata(fs::path(copy_key)).uid;
        meta.generated = {};
        if(!asset_writer::atomic_save_to_file(copy_meta.string(), meta))
        {
            return report_error(error, "Could not write the import settings of " + copy_key + ".");
        }
    }
    fs::copy_file(source, target, ec);
    if(!ec)
    {
        return true;
    }
    const std::string reason = ec.message();
    if(has_settings)
    {
        fs::remove(copy_meta, ec);
    }
    return report_error(error, "Could not copy " + key + " to " + copy_key + " (" + reason + ").");
}

auto is_script_file(const fs::path& path) -> bool
{
    return path.extension().generic_string() == ex::get_format<script>();
}

/// Why a script cannot be duplicated by renaming the type named after its file; empty when it can.
auto find_script_copy_obstacle(const std::string& stem, const std::vector<asset_compiler::declared_script_type>& types)
    -> std::string
{
    if(types.empty())
    {
        return "It declares no type that a copy could rename.";
    }
    std::string others;
    for(const auto& type : types)
    {
        others += type.name == stem ? std::string{} : (others.empty() ? "" : ", ") + type.name;
    }
    return others.empty() ? std::string{}
                          : "A copy would define these types a second time: " + others +
                                ". Only the type named after the file is renamed in a copy.";
}

/// The types the project's scripts declare, read from their sources.
auto collect_project_script_types() -> std::set<std::string>
{
    std::set<std::string> types;
    fs::error_code ec;
    for(fs::recursive_directory_iterator it(fs::resolve_protocol("app:/data"), ec), end; !ec && it != end; it.increment(ec))
    {
        std::string text;
        if(is_script_file(it->path()) && read_text_file(it->path(), text))
        {
            for(const auto& declared : asset_compiler::get_declared_script_types(text))
            {
                types.insert(declared.name);
            }
        }
    }
    return types;
}

/// The first "<name><number>" script beside @p source that is no file yet and whose class is not in @p taken_types,
/// counting on from the number the name ends in.
auto get_free_script_path(const fs::path& source, const std::set<std::string>& taken_types) -> fs::path
{
    // Longer numbers are part of the name, not a count.
    constexpr size_t MAX_COUNT_DIGITS = 6;
    const std::string stem = source.stem().string();
    const size_t name_end = stem.find_last_not_of("0123456789") + 1;
    const bool ends_in_count = name_end > 0 && name_end < stem.size() && stem.size() - name_end <= MAX_COUNT_DIGITS;
    const std::string name = ends_in_count ? stem.substr(0, name_end) : stem;
    int number = ends_in_count ? std::stoi(stem.substr(name_end)) : 0;
    std::string copy_stem;
    fs::path path;
    fs::error_code ec;
    do
    {
        copy_stem = name + std::to_string(++number);
        path = source.parent_path() / (copy_stem + ex::get_format<script>());
    } while(fs::exists(path, ec) || taken_types.count(copy_stem) != 0);
    return path;
}

/// @param taken_types The types the project's scripts declare, collected by the first script that is duplicated.
auto duplicate_script(asset_manager& am, const fs::path& source, hpp::optional<std::set<std::string>>& taken_types)
    -> duplicate_result
{
    duplicate_result result;
    const std::string key = fs::convert_to_protocol(source).generic_string();
    const std::string stem = source.stem().string();
    std::string text;
    if(!read_text_file(source, text))
    {
        report_error(&result.error, key + " could not be read.");
        return result;
    }
    if(const auto obstacle = find_script_copy_obstacle(stem, asset_compiler::get_declared_script_types(text)); !obstacle.empty())
    {
        report_error(&result.error, key + " was not duplicated. " + obstacle);
        return result;
    }
    // Paused, so no script build sees the copy before its class has its own name.
    if(!taken_types)
    {
        taken_types = collect_project_script_types();
    }
    const auto copy = get_free_script_path(source, *taken_types);
    fs::watcher::scoped_pause pause;
    if(!copy_file_with_settings(am, key, source, copy, &result.error))
    {
        return result;
    }
    if(!sync_script_class_name(copy, stem, copy.stem().string()))
    {
        fs::error_code ec;
        fs::remove(asset_writer::resolve_meta_file_for_key(fs::convert_to_protocol(copy).generic_string()), ec);
        fs::remove(copy, ec);
        report_error(&result.error, key + " was not duplicated. The class of the copy could not be renamed.");
        return result;
    }
    taken_types->insert(copy.stem().string());
    result.copy = copy;
    return result;
}

auto duplicate_file(asset_manager& am, const fs::path& source) -> duplicate_result
{
    duplicate_result result;
    const auto copy = get_free_copy_path(source.parent_path(), source.stem().string(), source.extension().string());
    if(copy_file_with_settings(am, fs::convert_to_protocol(source).generic_string(), source, copy, &result.error))
    {
        result.copy = copy;
    }
    return result;
}

auto duplicate_folder(asset_manager& am, const fs::path& source) -> duplicate_result
{
    duplicate_result result;
    result.copy = get_free_copy_path(source.parent_path(), source.filename().string(), {});
    // Paused, so no asset is imported before the files it reads are there too.
    fs::watcher::scoped_pause pause;
    fs::error_code ec;
    fs::create_directories(result.copy, ec);
    for(fs::recursive_directory_iterator it(source, ec), end; it != end && !ec; it.increment(ec))
    {
        const auto& entry = it->path();
        const auto target = result.copy / entry.lexically_relative(source);
        fs::error_code entry_ec;
        if(it->is_directory(entry_ec))
        {
            fs::create_directories(target, entry_ec);
        }
        else if(is_script_file(entry))
        {
            result.left_out_scripts.push_back(entry);
        }
        else if(entry.extension().generic_string() != ex::get_meta_format() &&
                !copy_file_with_settings(am, fs::convert_to_protocol(entry).generic_string(), entry, target, &result.error))
        {
            return result;
        }
    }
    if(ec)
    {
        report_error(&result.error, "Could not copy all of " + source.generic_string() + " (" + ec.message() + ").");
    }
    return result;
}
} // namespace

auto duplicate_entries(rtti::context& ctx, const std::vector<fs::path>& absolute_paths) -> std::vector<duplicate_result>
{
    auto& am = ctx.get_cached<asset_manager>();
    hpp::optional<std::set<std::string>> taken_types;
    std::vector<duplicate_result> results;
    for(const auto& path : absolute_paths)
    {
        fs::error_code ec;
        if(fs::is_directory(path, ec))
        {
            results.push_back(duplicate_folder(am, path));
        }
        else if(is_script_file(path))
        {
            results.push_back(duplicate_script(am, path, taken_types));
        }
        else
        {
            results.push_back(duplicate_file(am, path));
        }
    }
    return results;
}

auto find_project_copy_obstacle(const std::string& key) -> std::string
{
    const std::string extension = fs::path(key).extension().string();
    if(ex::is_format<gfx::shader>(extension))
    {
        return "A shader reads the files beside it, so a copy of it alone does not compile.";
    }
    if(ex::is_format<script>(extension))
    {
        return "A copy of a script would define its types a second time.";
    }
    return {};
}

auto copy_asset_into_project(rtti::context& ctx, const std::string& key, const fs::path& absolute_path, std::string* error)
    -> std::string
{
    const fs::path source = fs::absolute(fs::resolve_protocol(key));
    const std::string copy_key = fs::convert_to_protocol(absolute_path).generic_string();
    fs::error_code ec;
    if(const std::string obstacle = find_project_copy_obstacle(key); !obstacle.empty())
    {
        report_error(error, key + " was not copied. " + obstacle);
        return {};
    }
    if(!is_project_asset(copy_key))
    {
        report_error(error, "A copy of " + key + " goes into the project, under its data folder.");
        return {};
    }
    if(!fs::is_regular_file(source, ec))
    {
        report_error(error, key + " is not a file that can be copied.");
        return {};
    }
    if(fs::exists(absolute_path, ec))
    {
        report_error(error, copy_key + " exists already.");
        return {};
    }
    if(!copy_file_with_settings(ctx.get_cached<asset_manager>(), key, source, absolute_path, error))
    {
        return {};
    }
    return copy_key;
}

namespace
{
auto meta_path_of(const fs::path& asset_path) -> fs::path
{
    return fs::path(asset_path.generic_string() + ex::get_meta_format());
}

auto move_path(const fs::path& from, const fs::path& to, std::string* error) -> bool
{
    fs::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::rename(from, to, ec);
    return !ec ||
           report_error(error, "Could not move " + from.generic_string() + " to " + to.generic_string() + ": " + ec.message());
}

/// Moves an asset with its .meta, or a folder with everything in it. An asset whose .meta cannot
/// follow goes back, so it never ends up without its id.
auto move_with_meta(const fs::path& from, const fs::path& to, std::string* error) -> bool
{
    fs::error_code ec;
    const auto meta = meta_path_of(from);
    const bool has_meta = !fs::is_directory(from, ec) && fs::exists(meta, ec);
    if(!move_path(from, to, error))
    {
        return false;
    }
    if(has_meta && !move_path(meta, meta_path_of(to), error))
    {
        std::string ignored;
        move_path(to, from, &ignored);
        return false;
    }
    return true;
}

auto get_data_directory() -> fs::path
{
    return fs::absolute(fs::resolve_protocol(ex::get_data_directory_no_slash("app:/")));
}

/// A batch name that sorts by time: yyyymmdd-hhmmss-mmm.
auto make_trash_batch_name() -> std::string
{
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm local_tm{};
#ifdef _WIN32
    localtime_s(&local_tm, &time);
#else
    localtime_r(&time, &local_tm);
#endif
    std::ostringstream name;
    name << std::put_time(&local_tm, "%Y%m%d-%H%M%S") << "-" << std::setw(3) << std::setfill('0') << milliseconds;
    return name.str();
}

/// Whether path lies below the data folder, not at it or outside it.
auto is_inside_data_folder(const fs::path& path, const fs::path& data_root) -> bool
{
    const auto relative = path.lexically_normal().lexically_relative(data_root.lexically_normal());
    return !relative.empty() && relative != "." && *relative.begin() != "..";
}

/// Why @p paths cannot go to the trash; empty when they can.
auto find_trash_problem(const std::vector<fs::path>& paths, const fs::path& data_root) -> std::string
{
    for(const auto& path : paths)
    {
        if(!is_inside_data_folder(path, data_root))
        {
            return "Only entries inside the data folder go to the trash, and " + path.generic_string() +
                   " is not one of them.";
        }
    }
    return {};
}

/// Copies an asset with its .meta.
auto copy_with_meta(const fs::path& from, const fs::path& to, std::string* error) -> bool
{
    fs::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::copy_file(from, to, ec);
    const auto meta = meta_path_of(from);
    fs::error_code exists_ec;
    if(!ec && fs::exists(meta, exists_ec))
    {
        fs::copy_file(meta, meta_path_of(to), ec);
    }
    return !ec ||
           report_error(error, "Could not copy " + from.generic_string() + " to " + to.generic_string() + ": " + ec.message());
}

/// Whether batch names a folder right inside the trash, as list_trash_batches lists them: a name such as
/// ".", "a/b" or a drive ("C:") would reach elsewhere.
auto is_listed_trash_batch(const std::string& batch) -> bool
{
    const fs::path name(batch);
    const bool is_plain_name = !batch.empty() && !name.has_root_path() && name.filename() == name &&
                               name != "." && name != "..";
    fs::error_code ec;
    return is_plain_name && fs::is_directory(get_trash_directory() / name, ec);
}
} // namespace

auto get_trash_directory() -> fs::path
{
    return fs::absolute(fs::resolve_protocol("app:/editor/trash"));
}

auto move_to_trash(const std::vector<fs::path>& paths, std::string& batch, std::string* error) -> bool
{
    batch = make_trash_batch_name();
    const auto batch_root = get_trash_directory() / batch;
    const auto data_root = get_data_directory();
    if(auto problem = find_trash_problem(paths, data_root); !problem.empty())
    {
        return report_error(error, std::move(problem));
    }
    // Paused, the watcher never meets an asset whose .meta has already left.
    fs::watcher::scoped_pause pause;
    for(const auto& path : paths)
    {
        if(!move_with_meta(path, batch_root / path.lexically_relative(data_root), error))
        {
            return false;
        }
    }
    return true;
}

auto copy_to_trash(const std::vector<fs::path>& paths, std::string& batch, std::string* error) -> bool
{
    batch = make_trash_batch_name();
    const auto batch_root = get_trash_directory() / batch;
    const auto data_root = get_data_directory();
    if(auto problem = find_trash_problem(paths, data_root); !problem.empty())
    {
        return report_error(error, std::move(problem));
    }
    return std::all_of(paths.begin(),
                       paths.end(),
                       [&](const fs::path& path)
                       {
                           return copy_with_meta(path, batch_root / path.lexically_relative(data_root), error);
                       });
}

auto restore_from_trash(const std::string& batch, std::vector<fs::path>& restored, std::string* error) -> bool
{
    const auto batch_root = get_trash_directory() / batch;
    fs::error_code ec;
    if(!is_listed_trash_batch(batch))
    {
        return report_error(error, "No trash batch " + batch);
    }
    std::vector<fs::path> files;
    std::vector<fs::path> folders;
    const auto meta_format = ex::get_meta_format();
    for(fs::recursive_directory_iterator it(batch_root, ec), end; it != end && !ec; it.increment(ec))
    {
        fs::error_code entry_ec;
        if(it->is_directory(entry_ec))
        {
            folders.push_back(it->path());
        }
        else if(it->path().extension().generic_string() != meta_format)
        {
            files.push_back(it->path());
        }
    }
    const auto data_root = get_data_directory();
    std::vector<std::string> taken;
    {
        fs::watcher::scoped_pause pause;
        for(const auto& folder : folders)
        {
            fs::create_directories(data_root / folder.lexically_relative(batch_root), ec);
        }
        for(const auto& file : files)
        {
            const auto target = data_root / file.lexically_relative(batch_root);
            fs::error_code exists_ec;
            std::string move_error;
            if(fs::exists(target, exists_ec) || !move_with_meta(file, target, &move_error))
            {
                taken.push_back(file.lexically_relative(batch_root).generic_string());
                continue;
            }
            restored.push_back(target);
        }
    }
    if(!taken.empty())
    {
        return report_error(error, fmt::format("Left in the trash, their place is taken: {}", fmt::join(taken, ", ")));
    }
    fs::remove_all(batch_root, ec);
    return true;
}

auto list_trash_batches() -> std::vector<std::string>
{
    std::vector<std::string> batches;
    fs::error_code ec;
    for(fs::directory_iterator it(get_trash_directory(), ec), end; it != end && !ec; it.increment(ec))
    {
        if(it->is_directory(ec))
        {
            batches.push_back(it->path().filename().string());
        }
    }
    std::sort(batches.rbegin(), batches.rend());
    return batches;
}

auto list_trash_batch_entries(const std::string& batch) -> std::vector<fs::path>
{
    std::vector<fs::path> entries;
    if(!is_listed_trash_batch(batch))
    {
        return entries;
    }
    const auto batch_root = get_trash_directory() / batch;
    const auto meta_format = ex::get_meta_format();
    fs::error_code ec;
    for(fs::recursive_directory_iterator it(batch_root, ec), end; it != end && !ec; it.increment(ec))
    {
        fs::error_code entry_ec;
        const bool is_folder = it->is_directory(entry_ec);
        const bool is_entry = is_folder ? fs::is_empty(it->path(), entry_ec)
                                        : it->path().extension().generic_string() != meta_format;
        if(is_entry)
        {
            entries.push_back(it->path().lexically_relative(batch_root));
        }
    }
    std::sort(entries.begin(), entries.end());
    return entries;
}

auto empty_trash(std::string* error) -> bool
{
    std::vector<std::string> kept;
    for(const auto& batch : list_trash_batches())
    {
        fs::error_code ec;
        fs::remove_all(get_trash_directory() / batch, ec);
        if(ec)
        {
            kept.push_back(batch);
        }
    }
    return kept.empty() ||
           report_error(error, fmt::format("Could not delete the trash batches {}.", fmt::join(kept, ", ")));
}

namespace
{
/// Whether a generated file was edited, as last worked out, with what it was worked out from.
struct edited_state
{
    bool is_known{};
    fs::file_time_type write_time{};
    std::string fingerprint;
    bool is_edited{};
};

/// Hashes the file only when its write time or its record changed since it was last hashed.
auto is_generated_file_edited(const hpp::uuid& uid, const fs::path& path, const asset_generated_info& generated) -> bool
{
    static std::unordered_map<hpp::uuid, edited_state> states;
    fs::error_code err;
    const auto write_time = fs::last_write_time(path, err);
    auto& state = states[uid];
    if(!state.is_known || state.write_time != write_time || state.fingerprint != generated.fingerprint)
    {
        state = {true, write_time, generated.fingerprint, generated_asset::is_edited(path, generated)};
    }
    return state.is_edited;
}

auto load_generated_info(const std::string& asset_key) -> asset_generated_info
{
    asset_meta meta;
    load_from_file(asset_writer::resolve_meta_file_for_key(asset_key).string(), meta);
    return meta.generated;
}
} // namespace

auto get_generated_status(asset_manager& am, const hpp::uuid& uid) -> generated_status
{
    generated_status status;
    if(uid.is_nil())
    {
        return status;
    }
    const auto info = am.get_metadata(uid);
    const auto& generated = info.meta.generated;
    if(!generated.is_generated())
    {
        return status;
    }
    status.is_generated = true;
    status.source_key = am.get_metadata(generated.source_uid).location;
    status.source_name = fs::path(status.source_key).filename().string();
    status.is_edited = is_generated_file_edited(uid, resolve_asset_source_path(info.location), generated);
    return status;
}

auto reset_to_imported(rtti::context& ctx, const std::string& asset_key, std::string* error) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto generated = load_generated_info(asset_key);
    if(!generated.is_generated())
    {
        return report_error(error, fmt::format("{} was not generated by an import", asset_key));
    }
    const auto source_key = am.get_metadata(generated.source_uid).location;
    if(source_key.empty())
    {
        return report_error(error, fmt::format("The model {} was generated from is no longer in the project", asset_key));
    }
    if(!generated_asset::release_to_import(am, resolve_asset_source_path(asset_key)))
    {
        return report_error(error, fmt::format("Could not update the .meta of {}", asset_key));
    }
    reimport_key(source_key);
    return true;
}

} // namespace unravel::asset_actions
