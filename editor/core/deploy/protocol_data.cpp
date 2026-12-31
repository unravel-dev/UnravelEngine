#include "protocol_data.h"
#include "files.h"
#include "releases.h"
#include "texture_variants.h"

#include <engine/assets/impl/asset_extensions.h>
#include <engine/meta/video/video_clip.hpp>
#include <engine/rendering/clusters/cluster_mesh.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <algorithm>

namespace unravel::deployment
{
namespace
{
/// Whether the compiled file at `relative` in the protocol's compiled folder is an image texture's, which each texture
/// set compiles in its own formats. A Render Texture's description is the same in every set.
auto is_texture_file(const std::string& protocol, const fs::path& relative) -> bool
{
    return is_image_texture_key(get_source_key(protocol, relative));
}

/// Whether `file` is a compiled shader of one of `job`'s shader sets.
auto is_shader_set_file(const protocol_job& job, const fs::path& file) -> bool
{
    const auto extension = file.extension().generic_string();
    return std::any_of(job.shader_sets.begin(),
                       job.shader_sets.end(),
                       [&extension](const shader_set_job& set)
                       {
                           return set.renderer_extension == extension;
                       });
}

/// Removes the packs (ex::get_set_pack_file_name) of the sets among `names` that `shipped` does not list, left by an
/// earlier build: the page would download them and the game mount them over the protocol's pack.
template<typename Names, typename Sets>
void remove_unshipped_set_packs(const fs::path& protocol_root, const Names& names, const Sets& shipped)
{
    for(const auto* name : names)
    {
        const bool is_shipped = std::any_of(shipped.begin(),
                                            shipped.end(),
                                            [name](const auto& set)
                                            {
                                                return set.name == name;
                                            });
        if(!is_shipped)
        {
            remove_file_or_throw(protocol_root / ex::get_set_pack_file_name(name));
        }
    }
}

/// Writes `pack` with the shipped files `is_in_set` takes, from the compiled cache under `cooked`, without the index.
void write_set_pack(const protocol_job& job, const cooked_folders& cooked, const compiled_file_filter& is_in_set, const fs::path& pack)
{
    auto inputs = collect_pack_inputs(job.compiled_root, cooked, {}, is_in_set);
    std::erase_if(inputs,
                  [](const fs::pack_input& input)
                  {
                      return input.name == ex::get_asset_index_file_name();
                  });
    write_pack_file(pack, inputs);
}

/// Writes a pack per texture set of `job`, each holding the shipped textures as the set compiles them.
void write_texture_set_packs(const protocol_job& job, const compiled_file_filter& is_shipped)
{
    const compiled_file_filter is_shipped_texture = [&](const fs::path& file, const fs::path& relative)
    {
        return is_shipped(file, relative) && is_texture_file(job.protocol, relative);
    };
    for(const auto& set : job.texture_sets)
    {
        write_set_pack(job, set.cooked, is_shipped_texture, job.protocol_root / ex::get_set_pack_file_name(set.name));
    }
}

/// Writes a pack per shader set of `job`, each holding the shipped shaders compiled for its graphics API.
void write_shader_set_packs(const protocol_job& job, const compiled_file_filter& is_shipped)
{
    for(const auto& set : job.shader_sets)
    {
        const compiled_file_filter is_set_shader = [&](const fs::path& file, const fs::path& relative)
        {
            return is_shipped(file, relative) && file.extension().generic_string() == set.renderer_extension;
        };
        write_set_pack(job, job.cooked, is_set_shader, job.protocol_root / ex::get_set_pack_file_name(set.name));
    }
}

/// Whether @p relative (to the compiled cache) is a terrain bake: .terrain/<key>.tdata.
auto is_terrain_bake_file(const fs::path& relative) -> bool
{
    return relative.extension() == ".tdata" && !relative.empty() && relative.begin()->generic_string() == ".terrain";
}

/// Whether @p relative (to the compiled cache) is a navigation file: .navmesh/<key>.nav.
auto is_nav_bake_file(const fs::path& relative) -> bool
{
    return relative.extension() == ".nav" && !relative.empty() && relative.begin()->generic_string() == ".navmesh";
}

/// Whether @p file holds the clusters of a model.
auto is_clusters_file(const fs::path& file) -> bool
{
    return file.extension() == cluster_mesh_extension;
}

/// The file a mirror of @p job's compiled folder copies for each compiled file: its cooked variant where one ships, so
/// an unchanged file is not written twice, the compiled file and then its variant over it.
auto make_shipped_source(const protocol_job& job) -> fs::mirror_source
{
    return [&job](const fs::path& file, const fs::path& relative)
    {
        return get_shipped_variant(job.cooked, relative, file);
    };
}

/// Whether @p file belongs to a script library the deploy built (one of @p job's cooked files) that has no such part any
/// more: a package's scripts build into it or into a part, and that changes.
auto is_outdated_library_part(const protocol_job& job, const fs::path& file) -> bool
{
    const auto library = file.parent_path() / script_system::get_lib_name(job.protocol);
    if(!is_loose_only_file(file) || !script_system::is_library_file(library, file))
    {
        return false;
    }
    auto part = file.filename();
    part.replace_extension(library.extension());
    return std::any_of(job.cooked.begin(),
                       job.cooked.end(),
                       [&library, &part](const fs::path& cooked)
                       {
                           return is_present(cooked / library.filename()) && !is_present(cooked / part);
                       });
}

/// Whether @p file is a .NET or native library the project's scripts use in the editor and not in the build: the deploy
/// puts those of the build's platform among @p job's cooked files.
auto is_editor_plugin(const protocol_job& job, const fs::path& file, const fs::path& relative) -> bool
{
    return script_system::is_plugin_file(script_system::get_lib_name(job.protocol), file) &&
           get_shipped_variant(job.cooked, relative, {}).empty();
}

/// Whether the build ships @p file, one the runtime loads by path.
auto is_shipped_loose_file(const protocol_job& job, const fs::path& file, const fs::path& relative) -> bool
{
    return is_shipped_compiled_file(file, job.with_debug_symbols) && !is_outdated_library_part(job, file) &&
           !is_editor_plugin(job, file, relative);
}

auto make_shipped_filter(const protocol_job& job) -> compiled_file_filter
{
    return [&job](const fs::path& file, const fs::path& relative)
    {
        if(is_terrain_bake_file(relative))
        {
            return job.terrain_files.count(relative.generic_string()) != 0;
        }
        if(is_nav_bake_file(relative))
        {
            return job.nav_files.count(relative.generic_string()) != 0;
        }
        if(!job.ships_clusters && is_clusters_file(file))
        {
            return false;
        }
        return is_shipped_loose_file(job, file, relative) &&
               !is_other_shader_variant(file, job.shader_variants) && !job.left_out.contains(get_source_key(job.protocol, relative));
    };
}

/// The loose build: every shipped compiled file mirrored, the cooked variants over them, no pack.
void deploy_loose(const protocol_job& job, const fs::path& destination, const compiled_file_filter& is_shipped)
{
    // A pack left from an earlier build would be mounted over the loose files.
    remove_file_or_throw(job.protocol_root / ex::get_pack_file_name());
    remove_patch_packs(job.protocol_root, 1);
    mirror_or_throw(job.compiled_root,
                    destination,
                    [&](const fs::path& file)
                    {
                        return is_shipped(file, file.lexically_relative(job.compiled_root));
                    },
                    make_shipped_source(job));
    // The cooked files that have no compiled file, such as a shader for a renderer the editor does not compile for.
    copy_cooked_or_throw(job.cooked, destination, is_shipped);
}

/// Whether @p file is a Video Clip's data that @p job's page keeps as a file of its own, outside the pack.
auto is_page_media_file(const protocol_job& job, const fs::path& file) -> bool
{
    return job.keeps_video_data_loose && is_video_data_file(file);
}

/// The packed build: only what the runtime loads by path and what the page keeps stay loose; the pack reads the rest
/// straight from the compiled cache.
void deploy_packed(const protocol_job& job, const fs::path& destination, const fs::path& index, const compiled_file_filter& is_shipped)
{
    const compiled_file_filter is_loose = [&](const fs::path& file, const fs::path& relative)
    {
        return is_loose_only_file(file) ? is_shipped_loose_file(job, file, relative)
                                        : is_page_media_file(job, file) && is_shipped(file, relative);
    };
    // A script library the deploy built ships in place of the editor's, a cooked clip's data in place of the editor's.
    mirror_or_throw(job.compiled_root,
                    destination,
                    [&](const fs::path& file)
                    {
                        return (is_loose_only_file(file) || is_page_media_file(job, file)) &&
                               is_loose(file, file.lexically_relative(job.compiled_root));
                    },
                    make_shipped_source(job));
    copy_cooked_or_throw(job.cooked, destination, is_loose);
    // With texture or shader sets, the protocol's pack ships none of their files: each set's pack holds them.
    const compiled_file_filter is_packed = [&](const fs::path& file, const fs::path& relative)
    {
        return is_shipped(file, relative) && !is_page_media_file(job, file) &&
               (job.texture_sets.empty() || !is_texture_file(job.protocol, relative)) && !is_shader_set_file(job, file);
    };
    const auto inputs = collect_pack_inputs(job.compiled_root, job.cooked, index, is_packed);
    if(job.patch_release_pack.empty())
    {
        write_full_pack(job.protocol_root, inputs);
    }
    else
    {
        write_patch_over_release(job.protocol_root, inputs, job.patch_release_pack);
    }
    write_texture_set_packs(job, is_shipped);
    write_shader_set_packs(job, is_shipped);
}
} // namespace

void deploy_protocol_data(const protocol_job& job)
{
    const auto destination = job.protocol_root / ex::get_compiled_directory_no_slash();
    const auto index = job.protocol_root / ex::get_asset_index_file_name();
    fs::error_code ec;
    fs::remove(job.protocol_root / LEGACY_ASSET_INDEX_NAME, ec);
    write_asset_index(job.database,
                      index,
                      [&job](const std::string& location)
                      {
                          return !is_code_asset_key(location) && !job.left_out.contains(location);
                      });
    const auto is_shipped = make_shipped_filter(job);
    remove_unshipped_set_packs(job.protocol_root, ex::TEXTURE_SET_NAMES, job.texture_sets);
    remove_unshipped_set_packs(job.protocol_root, ex::SHADER_SET_NAMES, job.shader_sets);
    if(!job.is_packed)
    {
        deploy_loose(job, destination, is_shipped);
        return;
    }
    deploy_packed(job, destination, index, is_shipped);
    // The index travels inside the pack; a loose one beside it is not the build's.
    remove_file_or_throw(index);
}

} // namespace unravel::deployment
