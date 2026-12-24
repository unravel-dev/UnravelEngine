#pragma once

#include <context/context.hpp>
#include <engine/assets/asset_handle.h>
#include <engine/assets/asset_storage.h>
#include <engine/rendering/render_texture.h>
#include <math/math.h>
#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>

#include <string>
#include <vector>

namespace unravel
{
struct physics_material;
class mesh;
struct foliage_type;
class foliage_store;
class destructible;
struct animation_controller;
struct material_graph;
enum class material_domain : uint8_t;
class material;
class material_instance;
class asset_manager;
}

namespace gfx
{
struct texture;
}

namespace unravel::asset_actions
{

/**
 * @brief Whether the asset @p key names belongs to the open project: a key under app:/data. Only those are edited.
 *        What the engine and the editor ship (engine:/..., editor:/...) is shared by every project and replaced by
 *        an update, so the Inspector, the asset windows and the MCP tools show it and never write it.
 */
auto is_project_asset(const std::string& key) -> bool;

/// Who ships the asset @p key names, for a sentence about it: "the engine", or "the editor" for anything else that
/// is not the project's. Empty for a project asset.
auto get_asset_shipper(const std::string& key) -> std::string;

/// Why the asset @p key names is not edited, as one sentence: "standard.mat ships with the engine, so it is not
/// changed here." Empty for a project asset.
auto get_shipped_asset_note(const std::string& key) -> std::string;

/// Why a copy of the asset @p key names would not work on its own, as one sentence; empty when it would. A shader
/// reads the files beside it, and a copied script defines its types a second time.
auto find_project_copy_obstacle(const std::string& key) -> std::string;

/**
 * @brief Copies the asset file at @p key to @p absolute_path in the project's data folder, with its import
 *        settings under an id of the copy's own. The asset watcher imports the copy like any new file.
 * @return The copy's key; empty with @p error set when @p absolute_path is outside the project's data folder or
 *         taken, the asset does not work as a copy (find_project_copy_obstacle), or the file cannot be copied.
 */
auto copy_asset_into_project(rtti::context& ctx,
                             const std::string& key,
                             const fs::path& absolute_path,
                             std::string* error = nullptr) -> std::string;

/**
 * @brief Creates a physics material asset with default values at `absolute_path` and saves it.
 *        The content browser's Create menu and MCP both create materials through this.
 * @return The new asset's handle; empty when it could not be saved.
 */
auto create_physics_material(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<physics_material>;
/**
 * @brief Creates a Foliage Type with default values at `absolute_path` and saves it, drawing @p mesh when given.
 *        The content browser's Create menu, the foliage tools and MCP create types through this. It saves through
 *        save_foliage_type.
 * @return The new asset's handle; empty when it could not be saved.
 */
auto create_foliage_type(rtti::context& ctx, const fs::path& absolute_path, const asset_handle<mesh>& mesh = {}) -> asset_handle<foliage_type>;
/**
 * @brief Creates an empty store of foliage instances at `absolute_path` and saves it: what a Foliage component's
 *        first stroke paints into.
 * @return The new asset's handle; empty when it could not be saved.
 */
auto create_foliage_store(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<foliage_store>;
/**
 * @brief Creates a Destructible with the default recipe at `absolute_path` and saves it, cutting @p model when given,
 *        for @p cut_scale (destructible_recipe::cut_scale).
 *        The asset watcher then compiles it, which cuts the model into pieces. The content browser's Create menu and
 *        Make Destructible, and MCP, create destructibles through this.
 * @return The new asset's handle; empty when it could not be saved.
 */
auto create_destructible(rtti::context& ctx,
                         const fs::path& absolute_path,
                         const asset_handle<mesh>& model = {},
                         const math::vec3& cut_scale = math::vec3(1.0f)) -> asset_handle<destructible>;
/**
 * @brief Where a Destructible of the model at @p model_path goes: beside the model, named "<model> Destructible",
 *        or with a number get_free_copy_path adds when that name is taken. Make Destructible and MCP name it so.
 */
auto get_destructible_path_for_model(const fs::path& model_path) -> fs::path;
/**
 * @brief The cut scale a Destructible is made for when an entity is drawn at @p scale: each axis's size, without its
 *        sign, rounded to hundredths, so entities drawn at nearly the same scale share one asset.
 */
auto round_destructible_cut_scale(const math::vec3& scale) -> math::vec3;
/**
 * @brief The Destructible an entity drawing @p model at @p cut_scale breaks with: the one named for the model (and
 *        the scale, when it is not 1) that already cuts @p model for that scale, so entities drawing the same model
 *        at the same scale share it, else a new one by that name (with a number when it is taken). A model of the
 *        project gets it beside the model, any other (a built-in shape) in the project's Destructibles folder.
 * @return The asset's handle; empty when a new one could not be saved.
 */
auto get_or_create_destructible_for_model(rtti::context& ctx,
                                          const asset_handle<mesh>& model,
                                          const math::vec3& cut_scale = math::vec3(1.0f))
    -> asset_handle<destructible>;
/**
 * @brief Turns on Generate LODs and Preserve Area in the import settings of a mesh that foliage draws, so its lower
 *        LODs thin out the leaf cards and grow the ones that stay; the mesh compiles again.
 * @return Whether the settings changed. A mesh outside the project, or one that already has them, keeps its own.
 */
auto use_preserve_area(rtti::context& ctx, const asset_handle<mesh>& mesh) -> bool;

/// The materials a Foliage Type's plants draw with, slot by slot (get_foliage_slot_material): the type's own, else the
/// mesh's imported one, else the default surface. Never waits: while the mesh loads, only the type's own are known.
auto get_foliage_type_materials(const foliage_type& type) -> std::vector<asset_handle<material>>;

/**
 * @brief Turns on Keep Alpha Coverage in the import settings of the textures @p drawn clips by
 *        (graph_material::get_coverage_textures), so its leaves keep their coverage at a distance.
 * @return Whether any settings changed. A texture outside the project, without mips, or that keeps it already
 *         keeps its own.
 */
auto use_alpha_coverage(rtti::context& ctx, const asset_handle<material>& drawn) -> bool;

/// Whether @p texture is an image of the project whose Color Space is still Automatic, so what draws it as a color
/// draws it pale (asset_compiler::is_color_space_undecided).
auto is_color_space_undecided(rtti::context& ctx, const asset_handle<gfx::texture>& texture) -> bool;

/**
 * @brief Sets the Color Space of @p texture, which something draws as a color, to sRGB while it is undecided
 *        (is_color_space_undecided). A Color Space the user chose stays.
 * @return Whether the settings changed.
 */
auto use_srgb_color_space(rtti::context& ctx, const asset_handle<gfx::texture>& texture) -> bool;

/**
 * @brief use_srgb_color_space for each texture that graph @p after shows as a color (find_material_graph_color_textures)
 *        and @p before did not: what an edit of a material does for the textures it brings in. The ones that were there
 *        keep their settings, since changing them changes how existing content looks.
 */
void use_srgb_for_new_color_textures(rtti::context& ctx, const material_graph& before, const material_graph& after);

/// The graph the file of @p asset, a graph material, holds: without the edits kept in memory alone. The loaded one's when
/// the file does not read.
auto load_saved_material_graph(const asset_handle<material>& asset) -> material_graph;

/// use_srgb_color_space for a texture an edit of the scene (a material instance, a terrain layer) shows as a color. Does
/// nothing during play: the edit goes when play ends, and the import settings would stay.
void use_srgb_for_scene_texture(rtti::context& ctx, const asset_handle<gfx::texture>& texture);

/// use_srgb_for_scene_texture for a material instance's edit: for each texture @p after overrides, where the shared material shows a color, with
/// another one than @p before drew there. Does nothing while the shared material loads.
void use_srgb_for_new_color_textures(rtti::context& ctx, const material_instance& before, const material_instance& after);

/**
 * @brief Gives the assets @p type draws the import settings plants want: Preserve Area for its mesh
 *        (use_preserve_area) and Keep Alpha Coverage for the textures its materials clip by (use_alpha_coverage).
 * @return Whether any settings changed.
 */
auto use_foliage_import_settings(rtti::context& ctx, const foliage_type& type) -> bool;
/**
 * @brief Saves a Foliage Type and gives the assets it draws the import settings plants want
 *        (use_foliage_import_settings); a type with Impostor on whose bake shows what it drew before is queued for a
 *        new bake (foliage_impostor_baker). The inspector, MCP and the foliage tools save types through this.
 * @return Whether the type was saved.
 */
auto save_foliage_type(rtti::context& ctx, const asset_handle<foliage_type>& type) -> bool;
/**
 * @brief Creates an animation controller with one Base layer holding an empty Idle state, saved at
 * @p absolute_path.
 */
auto create_animation_controller(rtti::context& ctx, const fs::path& absolute_path)
    -> asset_handle<animation_controller>;

/**
 * @brief Creates a PBR material asset with default values at `absolute_path` and saves it.
 *        The content browser's Create menu and MCP both create materials through this.
 * @return The new asset's handle; empty when it could not be saved.
 */
auto create_material(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<material>;

/**
 * @brief The graph a new graph material starts with: Base Color, Metallic and Roughness parameters wired into the
 * Surface Output.
 */
auto make_starter_material_graph() -> material_graph;
/// The graph a new material of @p domain starts from: for a decal, a tinted colour map with its alpha as the opacity;
/// for a post-process material, the scene's colour tinted at a Strength.
auto make_starter_material_graph(material_domain domain) -> material_graph;

/// The graph a new material function starts with: a Vector 3 input passed to an output.
auto make_starter_material_function() -> material_graph;

/// Saves a new material function made of @p graph at `absolute_path` (.mgraph). False when it cannot be written.
auto create_material_function(const fs::path& absolute_path, const material_graph& graph) -> bool;

/**
 * @brief Creates a graph material made of @p graph at `absolute_path` and saves it. Its compile writes the shader the
 *        graph generates into the compiled cache, beside the compiled material. A material already at that path
 *        keeps its asset and takes the graph (save_material_graph).
 * @return The asset's handle; empty when it could not be saved.
 */
auto create_material_graph(rtti::context& ctx, const fs::path& absolute_path, const material_graph& graph)
    -> asset_handle<material>;

/**
 * @brief Saves graph material @p asset with @p graph. The file is written from a copy: the loaded material keeps its
 *        graph and shader until the recompile the save starts reloads both together. The Material Graph window
 *        follows the reload.
 * @return The material written: a copy of the loaded asset, or a new one while it is not loaded; null when the asset
 *         is not a graph material, is not the project's (is_project_asset) or could not be saved.
 */
auto save_material_graph(rtti::context& ctx, const asset_handle<material>& asset, const material_graph& graph)
    -> std::shared_ptr<material>;

auto resolve_asset_source_path(const std::string& asset_key) -> fs::path;
auto resolve_asset_source_path(const fs::path& path) -> fs::path;

auto can_reimport(const fs::path& absolute_path) -> bool;

/**
 * @brief Removes the manifest of the compiled scene or prefab of @p source (a file path), so the next compile of it
 *        runs: a scene or prefab compile writes nothing while its manifest says the compiled file is current. Other
 *        sources compile whenever asked, and are left alone. For a forced recompile, before the source is touched.
 */
void drop_compiled_document_manifest(const fs::path& source);

/// Asks for a compile of the source at @p absolute_path, a scene or prefab included (drop_compiled_document_manifest).
void reimport_path(const fs::path& absolute_path);
void reimport_key(const std::string& asset_key);

template<typename T>
void reimport(const asset_handle<T>& asset)
{
    reimport_key(asset.id());
}

/// What the editor shows about an asset an import writes as a by-product, such as a model's default material.
struct generated_status
{
    bool is_generated{};
    /// Edited since its import wrote it, so imports keep it as it is.
    bool is_edited{};
    /// Key of the asset whose import writes this one; empty when that asset is no longer in the project.
    std::string source_key;
    /// File name of that asset.
    std::string source_name;
};

/**
 * @brief The import status of the asset @p uid, read from the asset database. Whether it was edited is worked out
 *        from its file again only when the file or its record changes, so this can be asked for every asset on
 *        screen every frame. Main thread only.
 */
auto get_generated_status(asset_manager& am, const hpp::uuid& uid) -> generated_status;

/**
 * @brief Brings an asset an import generated, such as a model's default material, back to what the import
 *        writes, discarding its edits: the next import of its source may overwrite it, and the source is
 *        reimported.
 * @return False with @p error set when the asset was not generated by an import or its source is gone.
 */
auto reset_to_imported(rtti::context& ctx, const std::string& asset_key, std::string* error = nullptr) -> bool;

auto is_valid_csharp_identifier(const std::string& name) -> bool;

/// Reads a whole text file. Returns false (with `error` set when given) if it cannot be opened.
auto read_text_file(const fs::path& path, std::string& out, std::string* error = nullptr) -> bool;

/// Writes `content` to `dst` atomically (temp file then rename), creating parent folders. Every
/// editor-side source write (scripts, UI documents, style sheets) goes through this.
auto write_text_file(const fs::path& dst, const std::string& content, std::string* error = nullptr) -> bool;

/// Creates a Render Texture (.rtex) at `absolute_path`: a texture of the default size that a camera renders into,
/// loaded at once; the asset compiler then builds it as the project's other assets. Empty when it could not be made.
auto create_render_texture(rtti::context& ctx, const fs::path& absolute_path) -> asset_handle<gfx::texture>;

/// The description the Render Texture at `key` holds in its file; empty when the file cannot be read.
auto read_render_texture(const std::string& key) -> hpp::optional<render_texture_desc>;

/// Writes `desc` as the Render Texture at `key`, which the asset compiler then builds again. False when the file
/// could not be written.
auto save_render_texture(const std::string& key, const render_texture_desc& desc) -> bool;

/// Creates a UI document (.rhtml) at `dst` from the engine's template.
auto create_ui_document(const fs::path& dst, std::string* error = nullptr) -> bool;

/// Creates a style sheet (.rcss) at `dst` from the engine's template.
auto create_style_sheet(const fs::path& dst, std::string* error = nullptr) -> bool;

/**
 * @brief Instantiate a ScriptComponent template (.cs.in), substituting #SCRIPTNAME#
 * with the destination file stem. Uses atomic write when possible.
 */
auto create_script_from_template(const fs::path& template_path,
                                 const fs::path& dst,
                                 std::string* error = nullptr) -> bool;

/**
 * @brief Creates a new ScriptComponent source in @p directory from the engine's template: named @p stem, or
 * @p stem with the first free number after it ("Mover", "Mover1", ...), so the name stays a C# class name and
 * no file is written over.
 * @return The file written, or an empty path with @p error set.
 */
auto create_new_script(const fs::path& directory, const std::string& stem, std::string* error = nullptr) -> fs::path;

/// The first free path "<stem> (n)<extension>" in @p directory, n counting from 0.
auto get_free_copy_path(const fs::path& directory, const std::string& stem, const std::string& extension) -> fs::path;

/// Renames a C# script's class along with its file when the class still has the old file name,
/// matching whole words only so identifiers that merely contain the name stay.
/// @return Whether the script was rewritten: not when a name is no plain identifier, the script does not use the old one
/// or the file cannot be written.
auto sync_script_class_name(const fs::path& script_path, const std::string& old_stem, const std::string& new_stem) -> bool;

/**
 * @brief Renames or moves a file or folder inside a watched data folder, as the Content Browser's
 *        rename and drag-and-drop do.
 *
 * The asset watcher sees the rename and moves the .meta with it, so the asset keeps its id and
 * every reference to it. A C# script whose class still has the old file name is renamed along.
 * @return False with @p error set when @p to exists or the move fails.
 */
auto rename_entry(const fs::path& from, const fs::path& to, std::string* error = nullptr) -> bool;

/// What duplicate_entries made of one entry.
struct duplicate_result
{
    /// The copy; empty when nothing was copied.
    fs::path copy;
    /// Why the copy is missing or not whole, as a full sentence. Empty for a whole copy.
    std::string error;
    /// The scripts of a duplicated folder, which stay out of its copy: they would define their types a second time.
    std::vector<fs::path> left_out_scripts;
};

/**
 * @brief Copies files and folders next to themselves, as the Content Browser's Duplicate does.
 *
 * A copy takes the first free "name (n)" name, and each file in it the import settings of its source under an id of
 * its own. A C# script takes the first free number after its name instead, and its class is renamed along; one that
 * declares other types too is refused, because a copy would define them a second time.
 * @return One result for each path, in their order.
 */
auto duplicate_entries(rtti::context& ctx, const std::vector<fs::path>& absolute_paths) -> std::vector<duplicate_result>;

/// The project's trash: <project>/editor/trash, outside the watched data folder.
auto get_trash_directory() -> fs::path;

/**
 * @brief Deletes assets and folders recoverably: moves them, each asset with its .meta, out of the
 *        project's data folder into a new batch folder of the trash.
 *
 * To the asset database the move is a delete. restore_from_trash puts a batch back with the same
 * ids, so references to the assets work again.
 * @param paths Absolute paths inside app:/data. A path outside it moves nothing and fails the call.
 * @param batch Receives the batch's name, which restore_from_trash takes.
 */
auto move_to_trash(const std::vector<fs::path>& paths, std::string& batch, std::string* error = nullptr) -> bool;

/**
 * @brief Keeps copies of files about to be replaced: copies each, with its .meta, into a new batch folder of the trash.
 *
 * The files stay where they are. restore_from_trash brings a copy back once the file that replaced it is gone from its
 * place, so the asset then is what it was, under its id.
 * @param paths Absolute paths of files inside app:/data. A path outside it copies nothing and fails the call.
 * @param batch Receives the batch's name, which restore_from_trash takes.
 */
auto copy_to_trash(const std::vector<fs::path>& paths, std::string& batch, std::string* error = nullptr) -> bool;

/**
 * @brief Moves a trash batch back into the data folder, each asset with its .meta.
 *
 * A file whose place in the data folder is taken stays in the batch and is reported in @p error.
 * @param restored Receives the absolute paths moved back.
 */
auto restore_from_trash(const std::string& batch, std::vector<fs::path>& restored, std::string* error = nullptr)
    -> bool;

/// The trash's batches, newest first.
auto list_trash_batches() -> std::vector<std::string>;

/**
 * @brief What a trash batch holds: its files, .meta files left out, and its empty folders.
 * @return Paths relative to the data folder, as restore_from_trash puts them back; empty for a
 *         name the trash does not list.
 */
auto list_trash_batch_entries(const std::string& batch) -> std::vector<fs::path>;

/// Deletes every trash batch for good.
auto empty_trash(std::string* error = nullptr) -> bool;

} // namespace unravel::asset_actions
