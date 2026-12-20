#include "asset_dependencies.h"
#include <engine/assets/impl/asset_extensions.h>
#include "importers/mesh_importer.h"

#include <engine/assets/impl/asset_reader.h>
#include <engine/meta/physics/destructible.hpp>
#include <engine/meta/rendering/graph_material.hpp>
#include <engine/meta/rendering/material.hpp>
#include <engine/meta/rendering/material_graph.hpp>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/rendering/mesh.h>
#include <engine/ui/ui_tree.h>
#include <graphics/shader.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <mutex>
#include <unordered_set>

namespace unravel
{
namespace asset_compiler
{

namespace
{
/// Shader/DCC exports may use Windows separators; normalize before fs::path parsing on POSIX.
auto normalize_dependency_path_string(std::string path) -> std::string
{
    string_utils::replace(path, "\\", "/");
    return path;
}

auto extract_href_from_link_tag(hpp::string_view link_tag) -> hpp::string_view
{
    size_t href_pos = link_tag.find("href=");
    if(href_pos == std::string::npos)
    {
        return {};
    }
    href_pos += 5;
    char quote_char = link_tag[href_pos];
    if(quote_char != '"' && quote_char != '\'')
    {
        return {};
    }
    href_pos++;
    size_t href_end = link_tag.find(quote_char, href_pos);
    if(href_end == std::string::npos)
    {
        return {};
    }
    return link_tag.substr(href_pos, href_end - href_pos);
}

auto resolve_ui_tree_dependency_path(const fs::path& href_value, const fs::path& base_file_path) -> fs::path
{
    if(fs::has_known_protocol(href_value))
    {
        return fs::resolve_protocol(href_value);
    }
    return fs::absolute(base_file_path.parent_path() / href_value);
}

auto visit_key_for_path(const fs::path& file_path) -> std::string
{
    return fs::absolute(file_path).string();
}

/// Directory shaderc treats as the include root, found by walking up to the `shaders` directory.
///
/// Shaders in this project include shared headers two ways: relative (`../common.sh`) and
/// root-relative (`gi/radiance_cache.sh`). Only the first resolves against the including file's
/// own directory, so the root has to be recovered to see the rest.
auto find_shader_include_root(const fs::path& file_path) -> fs::path
{
    for(fs::path current = file_path.parent_path(); !current.empty(); current = current.parent_path())
    {
        if(current.filename() == "shaders")
        {
            return current;
        }
        if(!current.has_parent_path() || current.parent_path() == current)
        {
            break;
        }
    }
    return file_path.parent_path();
}

/// The file an #include names, looked for where shaderc looks: the including file's directory, the shared shader include
/// root, and the engine's shaders, which every compile has on its include list. Relative-only resolution silently drops
/// every root-relative include -- `#include "gi/foo.sh"` from inside `shaders/gi/` becomes `shaders/gi/gi/foo.sh`, which
/// does not exist -- and an editor or project shader finds `common.sh` only among the engine's.
///
/// A dropped dependency is not a build error, it is a STALE BINARY: editing the shared header leaves every shader that
/// includes it compiled from the previous version, so writers and readers of a shared layout silently disagree. That
/// fails as corrupt data at runtime, with nothing pointing back at the build.
auto resolve_shader_include(const fs::path& file_path, const fs::path& include_path) -> fs::path
{
    const fs::path folders[] = {file_path.parent_path(), find_shader_include_root(file_path), fs::resolve_protocol("engine:/data/shaders")};
    for(const auto& folder : folders)
    {
        const fs::path candidate = fs::absolute(folder / include_path);
        fs::error_code err;
        if(fs::exists(candidate, err) && !err)
        {
            return candidate;
        }
    }
    return fs::absolute(folders[0] / include_path);
}

void resolve_shader_dependencies(const fs::path& file_path,
                                 std::vector<fs::path>& processed_files,
                                 std::unordered_set<std::string>& visited,
                                 bool is_root)
{
    if(!visited.insert(visit_key_for_path(file_path)).second)
    {
        return;
    }

    // Root source is watched separately; only emit external deps here.
    if(!is_root)
    {
        processed_files.push_back(file_path);
    }

    std::ifstream file(file_path);
    if(!file.is_open())
    {
        return;
    }

    const std::string include_keyword = "#include";
    std::string line;
    while(std::getline(file, line))
    {
        line.erase(0, line.find_first_not_of(" \t"));
        if(line.compare(0, include_keyword.length(), include_keyword) != 0)
        {
            continue;
        }
        size_t start = line.find_first_of("\"<") + 1;
        size_t end = line.find_last_of("\">");
        if(start == std::string::npos || end == std::string::npos || start >= end)
        {
            continue;
        }
        if(line[start - 1] == '<' && line[end] == '>')
        {
            continue;
        }
        const std::string include_path = normalize_dependency_path_string(line.substr(start, end - start));
        resolve_shader_dependencies(resolve_shader_include(file_path, include_path), processed_files, visited, false);
    }
}

void resolve_ui_tree_dependencies(const fs::path& file_path,
                                  std::vector<fs::path>& processed_files,
                                  std::unordered_set<std::string>& visited,
                                  bool is_root)
{
    if(!visited.insert(visit_key_for_path(file_path)).second)
    {
        return;
    }

    // Root source is watched separately; only emit linked deps here.
    if(!is_root)
    {
        processed_files.push_back(file_path);
    }

    std::ifstream file(file_path);
    if(!file.is_open())
    {
        return;
    }

    std::string content_str((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    hpp::string_view content(content_str);
    size_t pos = 0;
    while((pos = content.find("<link", pos)) != std::string::npos)
    {
        size_t tag_end = content.find('>', pos);
        if(tag_end == std::string::npos)
        {
            break;
        }
        hpp::string_view link_tag = content.substr(pos, tag_end - pos + 1);
        hpp::string_view href_value = extract_href_from_link_tag(link_tag);
        if(!href_value.empty())
        {
            fs::path resolved_path = resolve_ui_tree_dependency_path(fs::path(href_value), file_path);
            const auto& supported_deps = ex::get_suported_dependencies_formats<ui_tree>();
            auto extension = resolved_path.extension().string();
            if(std::find(supported_deps.begin(), supported_deps.end(), extension) != supported_deps.end())
            {
                resolve_ui_tree_dependencies(resolved_path, processed_files, visited, false);
            }
        }
        pos = tag_end + 1;
    }
}

} // namespace

template<>
void resolve_dependencies<gfx::shader>(const fs::path& file_path, std::vector<fs::path>& processed_files)
{
    std::unordered_set<std::string> visited;
    resolve_shader_dependencies(file_path, processed_files, visited, true);
}

template<>
void resolve_dependencies<ui_tree>(const fs::path& file_path, std::vector<fs::path>& processed_files)
{
    std::unordered_set<std::string> visited;
    resolve_ui_tree_dependencies(file_path, processed_files, visited, true);
}

template<>
void resolve_dependencies<mesh>(const fs::path& file_path, std::vector<fs::path>& processed_files)
{
    // Root .gltf/.obj is watched separately; only sidecars (.bin, textures, .mtl) are listed.
    const auto deps = importer::collect_mesh_external_dependencies(file_path);
    processed_files.insert(processed_files.end(), deps.begin(), deps.end());
}

template<>
void resolve_dependencies<material>(const fs::path& file_path, std::vector<fs::path>& processed_files)
{
    // Every material is a graph (a PBR material's file loads as the Standard graph).
    resolve_graph_material_shader_dependencies(processed_files);
    resolve_graph_material_function_dependencies(file_path, processed_files);
}

template<>
void resolve_dependencies<destructible>(const fs::path& file_path, std::vector<fs::path>& processed_files)
{
    auto recipe = std::make_shared<destructible>();
    if(!load_from_file(file_path.string(), recipe))
    {
        return;
    }
    const auto key = recipe->recipe.source.id();
    if(!key.empty() && fs::has_known_protocol(key))
    {
        processed_files.push_back(asset_reader::resolve_compiled_path(key));
    }
}

void resolve_graph_material_function_dependencies(const fs::path& file_path, std::vector<fs::path>& processed_files)
{
    std::shared_ptr<material> loaded;
    load_from_file(file_path.string(), loaded);
    const auto graph = safe_pointer_cast<graph_material>(loaded);
    if(!graph)
    {
        return;
    }
    for(const auto& key : collect_material_function_keys(graph->get_graph(), load_material_function))
    {
        processed_files.push_back(fs::resolve_protocol(key));
    }
}

void resolve_graph_material_shader_dependencies(std::vector<fs::path>& processed_files)
{
    static std::mutex mutex;
    static std::vector<file_stamp> stamps;
    static std::vector<fs::path> includes;
    std::lock_guard<std::mutex> lock(mutex);
    // The list comes from the files' text: valid as long as they are.
    if(!are_file_stamps_current(stamps))
    {
        includes.clear();
        std::unordered_set<std::string> visited;
        const auto shaders = fs::resolve_protocol("engine:/data/shaders");
        for(const auto& include : get_material_graph_shader_includes())
        {
            resolve_shader_dependencies(shaders / include, includes, visited, false);
        }
        stamps.clear();
        std::transform(includes.begin(), includes.end(), std::back_inserter(stamps), make_file_stamp);
    }
    processed_files.insert(processed_files.end(), includes.begin(), includes.end());
}

auto make_file_stamp(const fs::path& file) -> file_stamp
{
    fs::error_code ec;
    file_stamp stamp;
    stamp.file = file;
    stamp.write_time = fs::last_write_time(file, ec);
    stamp.size = ec ? 0 : fs::file_size(file, ec);
    return stamp;
}

auto are_file_stamps_current(const std::vector<file_stamp>& stamps) -> bool
{
    return !stamps.empty() && std::all_of(stamps.begin(),
                                          stamps.end(),
                                          [](const file_stamp& stamp)
                                          {
                                              return make_file_stamp(stamp.file) == stamp;
                                          });
}

} // namespace asset_compiler
} // namespace unravel
