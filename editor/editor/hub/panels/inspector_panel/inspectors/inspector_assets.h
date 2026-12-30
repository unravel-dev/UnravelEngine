#pragma once

#include "animation_clip_timeline.h"
#include <engine/rendering/render_texture.h>
#include "inspector.h"
#include "material_graph_edit.h"
#include <engine/assets/asset_handle.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/scene.h>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/material_instance.h>
#include <hpp/optional.hpp>
#include <uuid/generate_uuid.h>
#include <audiopp/source.h>

namespace gfx
{
struct texture;
}

namespace unravel
{
class mesh;
class material;
class graph_material;
struct physics_material;
struct foliage_type;
class foliage_store;
class destructible;
struct animation_clip;
struct animation_controller;
struct audio_clip;
struct video_clip;
class video_stream;
struct font;
struct prefab;
struct scene_prefab;
struct ui_tree;
struct style_sheet;

struct inspector_asset_handle : public crtp_meta_type<inspector_asset_handle, inspector>
{
};

struct inspector_asset_handle_texture : public crtp_meta_type<inspector_asset_handle_texture, inspector_asset_handle>
{
    void draw_image(const asset_handle<gfx::texture>& data, ImVec2 size);
    auto inspect_as_property(rtti::context& ctx, asset_handle<gfx::texture>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;

    asset_handle<gfx::texture> inspected_asset_;
    std::shared_ptr<texture_importer_meta> importer_;
    int inspected_mip_{};
    uintptr_t inspected_version_{};

private:
    /// A Render Texture: what its cameras rendered into it last, and its description, read from its file and
    /// written back when an edit finishes.
    auto inspect_render_texture(rtti::context& ctx, const asset_handle<gfx::texture>& data, ImVec2 size) -> inspect_result;

    /// The description of the inspected Render Texture as its file holds it, empty until it is read, and the file's
    /// write time when it was: a file written since (a tool, another editor) is read again.
    hpp::optional<render_texture_desc> render_texture_;
    fs::file_time_type render_texture_time_{};
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_texture, asset_handle<gfx::texture>)

struct inspector_asset_handle_material : public crtp_meta_type<inspector_asset_handle_material, inspector_asset_handle>
{
    /// The field of a material property. With a @p domain_key (the property's "material_domain" attribute: surface,
    /// decal or post_process), the picker offers materials of that domain and the field says when it holds another.
    auto inspect_as_property(rtti::context& ctx, asset_handle<material>& data, const std::string& domain_key = {}) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;

private:
    /// For a model's default material: a banner naming the model it comes from and whether imports still rewrite
    /// it, with Reset to Imported once it was edited.
    void inspect_import_origin(rtti::context& ctx, const asset_handle<material>& data);
    /// A graph material's rows: the way to its graph, then its parameters' and textures' defaults. An edit writes
    /// them into its graph, so the file and the Material Graph window take them; each finished edit is an undo step.
    auto inspect_graph(rtti::context& ctx, const asset_handle<material>& data, graph_material& mat) -> inspect_result;

    /// The graph a graph material's rows held when the edit in progress on them began: its undo step puts it back.
    struct graph_edit
    {
        hpp::uuid asset;
        material_graph before;
        /// The undo step, named after the row the edit is on.
        std::string step_name;
    };
    hpp::optional<graph_edit> graph_edit_;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_material, asset_handle<material>)

/**
 * @brief A model slot's material instance: every value the slot draws with, the overrides that differ from the shared
 * material (each with a revert), and whether the slot still draws together with the shared material's other models.
 * Editing a value overrides it.
 */
struct inspector_material_instance : public crtp_meta_type<inspector_material_instance, inspector>
{
    /// The instance's values are rows under its slot, lined up with the model's other rows.
    auto is_block() const -> bool override
    {
        return true;
    }

    /// The rows are the shared material's properties.
    auto get_rows_object(const entt::meta_any& value) const -> entt::meta_any override;
    /// A graph material's parameters and textures are rows too.
    auto holds_row_name(const entt::meta_any& value, const std::string& lowercase_text) const -> bool override;
    auto has_overridden_rows(const entt::meta_any& value) const -> bool override;

    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_material_instance, material_instance)


struct inspector_asset_handle_mesh : public crtp_meta_type<inspector_asset_handle_mesh, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<mesh>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;

    asset_handle<mesh> inspected_asset_;
    std::shared_ptr<mesh_importer_meta> importer_;
    uintptr_t inspected_version_{};
    /// The textures the inspected model's compile did not find (asset_compiler::read_missing_textures).
    std::vector<std::string> missing_textures_;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_mesh, asset_handle<mesh>)

struct inspector_asset_handle_animation : public crtp_meta_type<inspector_asset_handle_animation, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<animation_clip>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
    /// Edits nobody applied or reverted are applied rather than lost with the selection.
    void end_inspection(rtti::context& ctx) override;

    asset_handle<animation_clip> inspected_asset_;
    /// The import settings being edited, and as of the last finished edit (the base of the next
    /// undo step). Undo steps reach them through weak references: once Apply or Revert drops the
    /// staged copy, its steps do nothing.
    std::shared_ptr<animation_importer_meta> importer_;
    std::shared_ptr<animation_importer_meta> committed_;
    uintptr_t inspected_version_{};
    /// Events and curves of the import settings: timeline, scrubbing preview, editors.
    animation_clip_timeline timeline_;

private:
    void apply_import_settings(rtti::context& ctx);
    /// The finished edits differ from the settings the asset was imported with.
    auto has_unapplied_edits(rtti::context& ctx) const -> bool;
    void drop_staged_edits();
    void record_import_edit(rtti::context& ctx);
    void draw_unapplied_bar(rtti::context& ctx);
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_animation, asset_handle<animation_clip>)

struct inspector_asset_handle_prefab : public crtp_meta_type<inspector_asset_handle_prefab, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<prefab>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
    /// Lets go of the instance it shows, whose scripts must not outlive the project.
    void end_inspection(rtti::context& ctx) override;

private:
    auto get_prefab_entity(rtti::context& ctx, const asset_handle<prefab>& prefab) -> entt::handle;

    scene inspected_scene_{"inspector_asset_handle_prefab"};
    uintptr_t inspected_version_{};

    /// The cached authoring root, keyed by handle: it is detached from its instance link, so
    /// there is no prefab_component to find it by.
    entt::handle inspected_root_{};
    hpp::uuid inspected_uid_{};
    /// The inspected version did not load: not tried again until the prefab changes.
    bool inspected_failed_{};


};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_prefab, asset_handle<prefab>)

struct inspector_asset_handle_scene_prefab : public crtp_meta_type<inspector_asset_handle_scene_prefab, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<scene_prefab>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_scene_prefab, asset_handle<scene_prefab>)

struct inspector_asset_handle_physics_material : public crtp_meta_type<inspector_asset_handle_physics_material, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<physics_material>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_physics_material, asset_handle<physics_material>)

struct inspector_asset_handle_foliage_type : public crtp_meta_type<inspector_asset_handle_foliage_type, inspector_asset_handle>
{
    /// Ends an edit of several selected Foliage Types under way: it is recorded as one undo step and saved.
    void end_inspection(rtti::context& ctx) override;

    auto inspect_as_property(rtti::context& ctx, asset_handle<foliage_type>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_foliage_type, asset_handle<foliage_type>)

/// The settings of a Foliage Type: the sizes its levels take over at show as a bar.
struct inspector_foliage_type : public crtp_meta_type<inspector_foliage_type, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_foliage_type, foliage_type)

/// A Foliage component's instances: picked as a field; selected, a summary of what it holds.
struct inspector_asset_handle_foliage_store : public crtp_meta_type<inspector_asset_handle_foliage_store, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<foliage_store>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_foliage_store, asset_handle<foliage_store>)

/**
 * @brief A Destructible: picked as a field. Selected, its recipe, saved to its file when an edit finishes so the asset
 * compiles again and cuts its model anew, then what the last compile cut, with the cut's warnings at its Pieces row.
 */
struct inspector_asset_handle_destructible
    : public crtp_meta_type<inspector_asset_handle_destructible, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<destructible>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_destructible, asset_handle<destructible>)

struct inspector_asset_handle_animation_controller
    : public crtp_meta_type<inspector_asset_handle_animation_controller, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<animation_controller>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_animation_controller, asset_handle<animation_controller>)

struct inspector_asset_handle_audio_clip : public crtp_meta_type<inspector_asset_handle_audio_clip, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<audio_clip>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;

    asset_handle<audio_clip> inspected_asset_;
    std::shared_ptr<audio_importer_meta> importer_;
    uintptr_t inspected_version_{};

private:
    void inspect_clip(const std::shared_ptr<audio_clip>& clip);
    std::shared_ptr<audio::source> source_; ///< The audio source object.
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_audio_clip, asset_handle<audio_clip>)

/// A Video Clip: its facts, and a preview that plays it through the GPU's video decoder.
struct inspector_asset_handle_video_clip : public crtp_meta_type<inspector_asset_handle_video_clip, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<video_clip>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
    /// Closes the preview: its decoder holds GPU memory while open.
    void end_inspection(rtti::context& ctx) override;

private:
    /// Opens the preview on @p clip the first time it shows, then plays it and draws its picture and controls.
    void inspect_preview(const std::shared_ptr<video_clip>& clip);

    asset_handle<video_clip> inspected_asset_;
    uintptr_t inspected_version_{};
    /// The preview of the inspected clip, made the first time it shows; one that did not open says why.
    std::shared_ptr<video_stream> preview_;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_video_clip, asset_handle<video_clip>)


struct inspector_asset_handle_font : public crtp_meta_type<inspector_asset_handle_font, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<font>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_font, asset_handle<font>)

struct inspector_asset_handle_ui_tree : public crtp_meta_type<inspector_asset_handle_ui_tree, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<ui_tree>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_ui_tree, asset_handle<ui_tree>)

struct inspector_asset_handle_style_sheet : public crtp_meta_type<inspector_asset_handle_style_sheet, inspector_asset_handle>
{
    auto inspect_as_property(rtti::context& ctx, asset_handle<style_sheet>& data) -> inspect_result;
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_asset_handle_style_sheet, asset_handle<style_sheet>)


} // namespace unravel
