#pragma once
#include <engine/assets/asset_manager.h>
#include <engine/meta/rendering/shader_variants.hpp>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/settings/target_platform.h>
#include <filesystem/filesystem.h>

#include <bgfx/bgfx.h>

#include <string>
#include <vector>

namespace unravel
{
namespace asset_compiler
{

template<typename T>
auto compile(asset_manager& am, const fs::path& key, const fs::path& output_key, uint32_t flags = 0) -> bool;

template<typename T>
auto read_importer(asset_manager& am, const fs::path& key) -> std::shared_ptr<asset_importer_meta>;

/**
 * @brief Compiles the shader at `key` (a protocol or absolute path) to `output` for the renderer its extension
 *        names (".wgsl": WebGPU), with a manifest beside it, as the editor compiles its own cache.
 * @return False when it did not compile; the log says why.
 */
auto compile_shader(const fs::path& key, const fs::path& output) -> bool;

/**
 * @brief Whether `output` holds the shader at `key` as compile_shader would write it now: the file and its
 *        manifest exist, the manifest is of the current format, and the source and what it includes have the
 *        fingerprint it records.
 */
auto is_shader_compiled(const fs::path& key, const fs::path& output) -> bool;

/**
 * @brief Compiles the text of a shader that has no file, such as one generated, for `renderer`. Its includes are the
 *        engine's shader files alone: a file of the project of the same name never stands in for one.
 * @param shader_name What the shader is named in messages: its vs_, fs_ or cs_ prefix gives the stage. It need not
 *        exist.
 * @param temp_dir Where shaderc's input and output files are written meanwhile.
 * @param[out] variants Every variant the text declares, compiled; filled only when all of them compile.
 * @param[out] error When given: why it did not compile, the error lines of the first failed variant.
 * @return False when it did not compile; the log says why in full.
 */
auto compile_shader_text(const fs::path& shader_name,
                         const std::string& text,
                         bgfx::RendererType::Enum renderer,
                         const fs::path& temp_dir,
                         std::vector<compiled_shader_variant>& variants,
                         std::string* error = nullptr) -> bool;

/**
 * @brief Compiles the shader the graph material at `key` generates for `quality` (what its Quality Switch nodes pick),
 *        for the renderer `output`'s extension names, into `output`: the file beside the compiled material
 *        (get_graph_material_shader_file), or a deploy's cooked one. Leaves an `output` that holds it already as it is.
 * @return False when it did not compile; the log says why.
 */
auto compile_graph_material_shader(const fs::path& key,
                                   const fs::path& output,
                                   material_graph_quality quality = material_graph_quality::high) -> bool;

/// The file beside the compiled graph material at @p compiled_material_path that holds the path tracer's shader of its
/// graph (compile_graph_material_path_hit_shader) for the renderer of @p renderer_extension (".dxil").
auto get_graph_material_path_hit_shader_file(const std::string& compiled_material_path, const std::string& renderer_extension)
    -> std::string;

/// The files the editor keeps beside the compiled model at @p compiled_mesh_path, which move and go with it: the model as
/// rays meet it (get_traced_mesh_file), its clusters (get_cluster_mesh_file) and the textures its compile did not find
/// (get_missing_textures_file).
auto get_mesh_companion_files(const std::string& compiled_mesh_path) -> std::vector<fs::path>;

/// Whether @p file is one the editor alone reads beside a compiled asset: the path tracer's shader of a material
/// (get_graph_material_path_hit_shader_file) or a model's (get_mesh_companion_files) except its clusters, which a game reads
/// too. A deploy ships none of them.
auto is_editor_only_compiled_file(const fs::path& file) -> bool;

/// The file beside the compiled model at @p compiled_mesh_path that lists the textures its compile did not find.
auto get_missing_textures_file(const std::string& compiled_mesh_path) -> std::string;

/// The textures the materials of the model compiled to @p compiled_mesh_path name that its compile did not find, as the
/// model names them. Empty when it found them all.
auto read_missing_textures(const std::string& compiled_mesh_path) -> std::vector<std::string>;

/**
 * @brief Compiles the shader the editor's path tracer shades a graph material's hits with
 *        (material_graph_compile_options::is_path_hit) from its graph @p graph, for the renderer `output`'s extension
 *        names, into `output` (get_graph_material_path_hit_shader_file) unless it holds that code already, and reads
 *        the compiled variants. Slow when it compiles: run it off the main thread.
 * @param[out] variants The compiled variants.
 * @return False when it did not compile; the log says why.
 */
auto compile_graph_material_path_hit_shader(const material_graph& graph,
                                            const fs::path& output,
                                            std::vector<compiled_shader_variant>& variants) -> bool;

/// Whether the editor compiles a graph material's shader for the current renderer beside the compiled material. bgfx's
/// Noop renderer, which runs without a graphics device, has no shader format, so there is nothing to compile for it.
auto compiles_shaders_for_current_renderer() -> bool;

/// Whether `output` holds the shader the graph material at `key` generates now for `quality`, compiled for its renderer
/// as compile_graph_material_shader would compile it.
auto is_graph_material_shader_compiled(const fs::path& key,
                                       const fs::path& output,
                                       material_graph_quality quality = material_graph_quality::high) -> bool;

/**
 * @brief Writes to `output` the compiled graph material at `key` as a build of `quality` loads it: the hash and the
 *        binding of its graph compiled at that quality, which match the shader files a deploy cooks for that quality.
 * @return False when the material has no compiled file, is no material graph, or the file could not be written; the
 *         log says which.
 */
auto cook_graph_material(const fs::path& key, const fs::path& output, material_graph_quality quality) -> bool;

/**
 * @brief Compiles the foliage instances at `key` (a Foliage component's store) into `output`, with a manifest beside
 *        it, keeping the plants a foliage Density Scale of `density` draws (foliage_store::remove_thinned_out). The
 *        editor compiles its own cache at 1, which keeps every plant; a deploy cooks a profile that draws fewer.
 * @return False when the source does not load or the output cannot be written; the log says why.
 */
auto compile_foliage_instances(const fs::path& key, const fs::path& output, float density = 1.0f) -> bool;

/// Whether `output` holds the foliage instances at `key` as compile_foliage_instances writes them now for `density`.
auto is_foliage_instances_compiled(const fs::path& key, const fs::path& output, float density = 1.0f) -> bool;

/**
 * @brief Compiles the destructible at `key` into `output`, with a manifest beside it, its model cut into at most
 *        `max_pieces` pieces where its recipe can cut that few (fracture::cut_mesh_within). The editor compiles its own
 *        cache with no limit (0); a deploy cooks a profile that sets one (Physics > Max Destructible Pieces).
 * @return False when the source does not load or the output cannot be written; the log says why.
 */
auto compile_destructible(const fs::path& key, const fs::path& output, std::uint32_t max_pieces = 0) -> bool;

/// Whether `output` holds the destructible at `key` as compile_destructible writes it now for `max_pieces`.
auto is_destructible_compiled(const fs::path& key, const fs::path& output, std::uint32_t max_pieces = 0) -> bool;

/// Whether a game on `platform` plays a Video Clip's source file, as a browser's video element does, rather than
/// its pictures through the GPU's decoder.
auto keeps_video_source_file(target_platform platform) -> bool;

/**
 * @brief Compiles the Video Clip at `key` into `output`, with its data file (get_video_data_file) and a manifest
 *        beside it, for a game on `platform`: in a browser the page's video element plays the source file, so the
 *        data file is the source file whole; elsewhere the GPU's decoder plays the pictures the data file holds. The
 *        editor compiles its own cache for the desktop.
 * @return False when the source does not read or the output cannot be written; the log says why.
 */
auto compile_video_clip(const fs::path& key, const fs::path& output, target_platform platform) -> bool;

/// Whether `output` and its data file hold the Video Clip at `key` as compile_video_clip writes them now for
/// `platform`.
auto is_video_clip_compiled_for(const fs::path& key, const fs::path& output, target_platform platform) -> bool;

/**
 * @brief The import settings a source starts with, by the type its extension names; null for a type without any.
 *        A new source's .meta is written with them, so its first compile already has them.
 */
auto create_default_importer(const fs::path& source_path) -> std::shared_ptr<asset_importer_meta>;

/**
 * @brief Whether texture @p key with the settings @p importer compiles to its stored values, unconverted, for want of a
 *        Color Space: a material that shows such an image as a color shows it pale. False for a texture whose settings
 *        name a Color Space, for a normal map and an equirect, and for a source that stores linear light (.hdr, .exr)
 *        or no image at all (a Render Texture).
 */
auto is_color_space_undecided(const texture_importer_meta& importer, const std::string& key) -> bool;

/// One compiler diagnostic, as parsed from the C# compiler output.
struct script_compilation_entry
{
    /// Path to the file; empty for a message about no file.
    std::string file{};
    /// The place in the file, both counted from 1.
    int line{};
    int column{};
    /// The compiler's code of the message ("CS0246").
    std::string code{};
    /// The full line the compiler printed.
    std::string msg{};
};

/// The outcome of a build of one script library.
struct script_compilation_result
{
    bool has_run{false};
    bool succeeded{true};
    std::vector<script_compilation_entry> errors;
    std::vector<script_compilation_entry> warnings;
    /// The sources it compiled, as absolute paths.
    std::vector<std::string> files;
};

/**
 * @brief The diagnostics of the last build of the script library `library` ("app", "engine", "app-editor").
 *        The build already parses them for the log; this keeps the latest set so a caller can
 *        read exactly one build's errors instead of searching the log. Thread-safe.
 */
auto get_last_script_compilation(const std::string& library) -> script_compilation_result;
/// Makes `result` the last build of the script library `library`. Thread-safe.
void record_script_compilation(const std::string& library, script_compilation_result result);

/// The editor's own C# API (namespace Unravel.EditorTools): the scripts of editor:/data, built against the engine's
/// library. Editor data never ships.
inline constexpr const char* EDITOR_SCRIPT_LIBRARY = "editor";
/// A project's editor scripts: the scripts under a folder named Editor (EDITOR_SCRIPT_FOLDER), built against the
/// engine's, the project's and the editor's libraries. The project's own library leaves them out and they never ship.
inline constexpr const char* PROJECT_EDITOR_SCRIPT_LIBRARY = "app-editor";
/// The folder name, at any depth of a project's data, whose scripts are editor scripts.
inline constexpr const char* EDITOR_SCRIPT_FOLDER = "Editor";

/// Registers the editor's script libraries with the script system; before the first build of them.
void register_editor_script_libraries();

/// Whether the script at an asset key is an editor script: it lies below a folder of editor scripts.
auto is_editor_script_key(const std::string& key) -> bool;

/// A build of C# scripts given by their files.
struct script_build
{
    std::vector<fs::path> files;
    /// The library files it is built against; one that does not exist (a library without scripts has none) is left out.
    std::vector<fs::path> references;
    /// The library file it makes.
    fs::path output;
    /// Writes the library's symbols (.pdb) and its documentation (.xml) beside it.
    bool has_companion_files{};
    bool is_debug{};
    /// Reports public members without documentation and fields no script assigns too.
    bool reports_all_warnings{};
};

/// Runs a build apart from the registered libraries: nothing is recorded or logged. Slow (it runs the C# compiler); any
/// thread.
auto build_script_files(const script_build& build) -> script_compilation_result;

} // namespace asset_compiler
} // namespace unravel
