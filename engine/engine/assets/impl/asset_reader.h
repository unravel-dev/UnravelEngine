#pragma once
#include "asset_extensions.h"
#include "../../threading/threader.h"
#include "../asset_handle.h"
#include "../asset_flags.h"
#include <graphics/shader.h>

namespace gfx
{
struct texture;
struct shader;
} // namespace gfx

namespace unravel
{
class mesh;
class material;
struct prefab;
struct scene_prefab;
struct animation_clip;
struct animation_controller;
struct physics_material;
struct foliage_type;
class destructible;
class foliage_store;
struct audio_clip;
struct video_clip;
struct script;
struct font;
struct ui_tree;
struct style_sheet;
} // namespace unravel

namespace unravel
{
struct compiled_shader_variant;
} // namespace unravel

namespace unravel::asset_reader
{

auto resolve_compiled_key(const std::string& key) -> std::string;
auto resolve_compiled_path(const std::string& key) -> fs::path;

/**
 * @brief Compiled variants as one shader, as a shader asset loads them: the default variant is the shader itself, the
 * others its variants. Null without a default variant.
 * @param origin Where they were read or made, for an error message.
 * @param key What the shader is named in GPU captures.
 */
auto create_shader_from_variants(const std::vector<compiled_shader_variant>& compiled,
                                 const std::string& origin,
                                 const std::string& key) -> std::shared_ptr<gfx::shader>;

/**
 * @brief A handle to @p shader that belongs to no asset of its own (no uid), named @p key: a shader made at run time,
 * such as a graph material's or a preview's. Empty for a null @p shader.
 */
auto make_detached_shader_handle(tpp::thread_pool& pool, std::shared_ptr<gfx::shader> shader, const std::string& key)
    -> asset_handle<gfx::shader>;

/// A handle that belongs to no asset (make_detached_shader_handle) to the shader of compiled @p variants
/// (create_shader_from_variants), named @p key; empty when they hold no default variant.
auto create_detached_shader(tpp::thread_pool& pool, const std::vector<compiled_shader_variant>& variants, const std::string& key)
    -> asset_handle<gfx::shader>;

namespace detail
{
template<typename T>
inline auto compiled_extension() -> std::string
{
    return {};
}

template<>
inline auto compiled_extension<gfx::shader>() -> std::string
{
    return gfx::get_current_renderer_filename_extension();
}
} // namespace detail

/// Resolves the on-disk path of the cooked artifact for `key`, appending any
/// type-specific compiled suffix (e.g. the active renderer extension for shaders).
template<typename T>
inline auto resolve_compiled_path(const std::string& key) -> fs::path
{
    return fs::path(resolve_compiled_path(key).string() + detail::compiled_extension<T>());
}

/// Resolves the cooked artifact path for a source asset identified by `key`
/// and `source_extension`. Returns an empty path when the extension is not a
/// known importable source format.
auto resolve_compiled_asset_path(const std::string& key, const std::string& source_extension) -> fs::path;

template<typename T>
auto load_from_file(tpp::thread_pool& pool, asset_handle<T>& output, const std::string& key,
                    load_mode mode = load_mode::immediate) -> bool;

#define DECLARE_LOADER_SPEC(T)\
template<>\
auto load_from_file<T>(tpp::thread_pool& pool, asset_handle<T>& output, const std::string& key, load_mode mode) -> bool

DECLARE_LOADER_SPEC(gfx::shader);
DECLARE_LOADER_SPEC(gfx::texture);

/**
 * @brief load_from_file for a texture whose import settings call it a normal map or not (`is_normal_map`), which
 * decides how an ASTC one is read (gfx::get_normal_map_channels).
 */
auto load_texture_from_file(tpp::thread_pool& pool,
                            asset_handle<gfx::texture>& output,
                            const std::string& key,
                            load_mode mode,
                            bool is_normal_map) -> bool;
DECLARE_LOADER_SPEC(material);
DECLARE_LOADER_SPEC(mesh);
DECLARE_LOADER_SPEC(animation_clip);
DECLARE_LOADER_SPEC(animation_controller);
DECLARE_LOADER_SPEC(prefab);
DECLARE_LOADER_SPEC(scene_prefab);
DECLARE_LOADER_SPEC(physics_material);
DECLARE_LOADER_SPEC(foliage_type);
DECLARE_LOADER_SPEC(destructible);
DECLARE_LOADER_SPEC(foliage_store);
DECLARE_LOADER_SPEC(audio_clip);
DECLARE_LOADER_SPEC(video_clip);
DECLARE_LOADER_SPEC(font);
DECLARE_LOADER_SPEC(script);
DECLARE_LOADER_SPEC(ui_tree);
DECLARE_LOADER_SPEC(style_sheet);

template<typename T>
inline auto get_job_name() -> std::string
{
    return fmt::format("Loading {}", ex::get_type<T>());
}

template<typename T>
inline auto load_from_instance(tpp::thread_pool& pool, asset_handle<T>& output, std::shared_ptr<T> instance) -> bool
{
    auto job = pool.schedule(get_job_name<T>(),
                       [](std::shared_ptr<T> instance)
                       {
                           return instance;
                       },
                       instance)
                   .share();
    // A pool without workers runs a job only when it is waited for or in the next frame's pump. The instance is
    // here already, so it is ready at once, as a worker makes it ready a moment after it is scheduled.
    if(pool.get_workers_count() == 0)
    {
        job.wait();
    }

    output.set_internal_job(job);

    return true;
}
} // namespace unravel::asset_reader
