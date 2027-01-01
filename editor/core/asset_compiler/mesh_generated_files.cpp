#include "mesh_generated_files.h"
#include "asset_compiler.h"
#include "generated_asset.h"
#include "output_file.h"

#include <engine/assets/impl/asset_extensions.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/animation/animation.hpp>
#include <engine/meta/rendering/graph_material.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/profiler/profiler.h>
#include <logging/logging.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>

namespace unravel::asset_compiler
{
namespace
{

/// The id of the asset whose .meta is @p key: from the .meta itself, else from the database.
auto get_source_uid(asset_manager& am, const fs::path& key, const fs::path& source_path) -> hpp::uuid
{
    asset_meta meta;
    if(load_from_file(fs::resolve_protocol(key).string(), meta) && !meta.uid.is_nil())
    {
        return meta.uid;
    }
    return am.get_metadata_for_path(source_path).meta.uid;
}

/**
 * @brief Where a model writes its default material @p material_name: next to the model and named after it, so
 * two models in one folder never write the same file. An unnamed material takes the model's own name.
 */
auto get_default_material_path(const fs::path& dir, const fs::path& model_stem, const std::string& material_name)
    -> fs::path
{
    if(material_name.empty())
    {
        return (dir / model_stem).string() + ".mat";
    }
    return dir / (model_stem.string() + "_" + material_name + ".mat");
}

/// Conversions an older import baked an external texture into, as "<texture>_<conversion>.png" beside it.
constexpr std::array<const char*, 7> FORMER_TEXTURE_CONVERSIONS = {"SpecularToMetallicRoughness",
                                                                   "MetallicRoughness",
                                                                   "GlossinessToRoughness",
                                                                   "ShininessToRoughness",
                                                                   "ExtractMetallicChannel",
                                                                   "ExtractRoughnessChannel",
                                                                   "converted"};

auto is_texture_file_name(const std::string& name) -> bool
{
    const size_t dot = name.rfind('.');
    if(dot == std::string::npos)
    {
        return false;
    }
    return ex::is_image_texture_format(string_utils::to_lower(name.substr(dot)));
}

/// Whether @p name is how an import of the model @p model_stem names a texture it extracts or converts from the
/// model's file: "[<index>] <semantic> <model><extension>".
auto is_embedded_texture_output_of(const std::string& name, const std::string& model_stem) -> bool
{
    const size_t close = name.find("] ");
    const auto is_digit = [](char c)
    {
        return std::isdigit(static_cast<unsigned char>(c)) != 0;
    };
    if(name.empty() || name.front() != '[' || close == std::string::npos || close < 2 ||
       !std::all_of(name.begin() + 1, name.begin() + static_cast<std::ptrdiff_t>(close), is_digit))
    {
        return false;
    }
    const size_t semantic_end = name.find(' ', close + 2);
    if(semantic_end == std::string::npos || semantic_end == close + 2)
    {
        return false;
    }
    const std::string model_part = name.substr(semantic_end + 1);
    const size_t extension = model_part.rfind('.');
    return extension != std::string::npos && model_part.substr(0, extension) == model_stem &&
           is_texture_file_name(model_part);
}

/**
 * @brief Textures an older import of the model @p model_stem wrote beside it that this import, which wrote or read
 * @p textures, does not: embedded ones it extracted or converted, and conversions of the external ones it reads.
 */
auto find_former_texture_outputs(const fs::path& dir,
                                 const fs::path& model_stem,
                                 const std::vector<importer::imported_texture>& textures) -> std::vector<fs::path>
{
    std::set<fs::path> current;
    for(const auto& texture : textures)
    {
        current.insert((dir / texture.name).lexically_normal());
    }
    std::set<fs::path> former;
    const auto add_if_former = [&](const fs::path& path)
    {
        fs::error_code err;
        const auto normal = path.lexically_normal();
        if(current.count(normal) == 0 && fs::is_regular_file(normal, err))
        {
            former.insert(normal);
        }
    };
    const auto model = fs::to_utf8_string(model_stem);
    fs::error_code err;
    for(fs::directory_iterator it(dir, err), end; it != end && !err; it.increment(err))
    {
        if(is_embedded_texture_output_of(fs::to_utf8_string(it->path().filename()), model))
        {
            add_if_former(it->path());
        }
    }
    for(const auto& texture : textures)
    {
        if(texture.embedded_index >= 0 || texture.is_found_by_name)
        {
            continue;
        }
        const fs::path source = dir / texture.name;
        for(const char* conversion : FORMER_TEXTURE_CONVERSIONS)
        {
            fs::path converted = source.stem();
            converted += std::string("_") + conversion + ".png";
            add_if_former(source.parent_path() / converted);
        }
    }
    return {former.begin(), former.end()};
}

/// The folder the references to a model's textures are looked for in: the project's data folder holding it, or the
/// model's own folder outside one.
auto get_reference_root(const fs::path& dir) -> fs::path
{
    const auto data = fs::absolute(fs::resolve_protocol(ex::get_data_directory_no_slash("app:/"))).lexically_normal();
    const auto folder = fs::absolute(dir).lexically_normal();
    return folder == data || fs::is_any_parent_path(data, folder) ? data : folder;
}

/// Gives the material file that an older import named after the material alone its name of today, in every loaded handle too.
void adopt_former_material(asset_manager& am, const fs::path& former, const fs::path& path)
{
    if(generated_asset::adopt_former_file(am, former, path))
    {
        // The watcher reports the move later, and may report it as a delete of the old file, which would unload the material from
        // every model that uses it.
        am.rename_asset<material>(fs::convert_to_protocol(former).generic_string(), fs::convert_to_protocol(path).generic_string());
    }
}

} // namespace

auto write_default_materials(asset_manager& am,
                             const fs::path& key,
                             const fs::path& source,
                             const std::vector<importer::imported_material>& materials,
                             std::vector<hpp::uuid>& uids) -> bool
{
    const std::string source_name = source.string();
    APPLOG_INFO("Adding default material UIDs for {0}", source_name);
    const auto is_older_import = [](const fs::path& existing)
    {
        return is_legacy_material_file(existing.string());
    };
    const hpp::uuid source_uid = get_source_uid(am, key, source);
    bool is_written = true;
    std::vector<std::string> kept_names;
    std::vector<std::string> replaced_names;
    uids.reserve(materials.size());
    for(const auto& imported : materials)
    {
        const auto path = get_default_material_path(source.parent_path(), source.stem(), imported.name);
        if(!imported.name.empty())
        {
            adopt_former_material(am, source.parent_path() / (imported.name + ".mat"), path);
        }
        uids.push_back(am.add_asset_for_path(path, false));
        const auto result = generated_asset::write_file(am,
                                                        path,
                                                        uids.back(),
                                                        source_uid,
                                                        [&](const fs::path& temp)
                                                        {
                                                            save_to_file(temp.string(), imported.mat);
                                                        },
                                                        is_older_import);
        is_written = is_written && result != generated_asset::write_result::failed;
        if(result == generated_asset::write_result::kept_edited)
        {
            kept_names.push_back(path.filename().string());
        }
        else if(result == generated_asset::write_result::replaced_untracked)
        {
            replaced_names.push_back(path.filename().string());
        }
    }
    if(!replaced_names.empty())
    {
        APPLOG_INFO("{0}: replaced {1} default material(s) an older engine imported, before edits to them were "
                    "tracked: {2}.",
                    source_name,
                    replaced_names.size(),
                    fmt::join(replaced_names, ", "));
    }
    if(!kept_names.empty())
    {
        APPLOG_INFO("{0}: kept {1} edited default material(s) as they are: {2}. Reset to Imported in a "
                    "material's inspector takes the import again.",
                    source_name,
                    kept_names.size(),
                    fmt::join(kept_names, ", "));
    }
    return is_written;
}

void remove_former_textures(asset_manager& am, const fs::path& source, const std::vector<importer::imported_texture>& textures)
{
    const auto dir = source.parent_path();
    const auto former = find_former_texture_outputs(dir, source.stem(), textures);
    if(former.empty())
    {
        return;
    }
    const auto removed = generated_asset::remove_unreferenced_files(am, get_reference_root(dir), former);
    if(removed.empty())
    {
        return;
    }
    std::vector<std::string> names;
    std::transform(removed.begin(),
                   removed.end(),
                   std::back_inserter(names),
                   [](const fs::path& path)
                   {
                       return fs::to_utf8_string(path.filename());
                   });
    APPLOG_INFO("{0}: deleted {1} texture(s) an older import made that this import no longer uses and nothing "
                "in the project names: {2}.",
                source.string(),
                names.size(),
                fmt::join(names, ", "));
}

auto write_animation_clips(const fs::path& source, const std::vector<animation_clip>& animations) -> bool
{
    APP_SCOPE_PERF("Write Animations");
    bool is_written = true;
    for(const auto& animation : animations)
    {
        const std::string name = animation.name.empty() ? source.stem().string() : animation.name;
        const bool is_clip_written = write_output_file(source.parent_path() / (name + ".anim"),
                                                       source.string(),
                                                       [&](const fs::path& temp)
                                                       {
                                                           save_to_file(temp.string(), animation);
                                                       });
        is_written = is_written && is_clip_written;
    }
    return is_written;
}

auto get_missing_textures_file(const std::string& compiled_mesh_path) -> std::string
{
    return compiled_mesh_path + missing_textures_extension;
}

auto read_missing_textures(const std::string& compiled_mesh_path) -> std::vector<std::string>
{
    std::ifstream file(get_missing_textures_file(compiled_mesh_path));
    std::vector<std::string> textures;
    for(std::string line; std::getline(file, line);)
    {
        if(!line.empty())
        {
            textures.push_back(std::move(line));
        }
    }
    return textures;
}

auto write_missing_textures(const std::string& compiled_mesh_path, const std::string& source_name, const std::vector<std::string>& missing) -> bool
{
    const fs::path list = get_missing_textures_file(compiled_mesh_path);
    if(missing.empty())
    {
        fs::error_code err;
        fs::remove(list, err);
        return true;
    }
    return write_output_file(list,
                             source_name,
                             [&](const fs::path& temp)
                             {
                                 std::ofstream(temp) << fmt::format("{}\n", fmt::join(missing, "\n"));
                             });
}

} // namespace unravel::asset_compiler
