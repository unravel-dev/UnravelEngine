#pragma once
#include <engine/engine_export.h>

#include "engine/rendering/camera.h"
#include "engine/rendering/ecs/components/volume_component.h"
#include "engine/rendering/reflection_probe.h"
#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/ecs/ecs.h>
#include <engine/rendering/light.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/reflection_probe.h>

#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>

namespace unravel
{

/// Where something dropped into a view lands, and how it relates to the surface there.
struct drop_placement
{
    /// The point it lands on, on a surface or on the ground plane.
    math::vec3 contact{0.0f, 0.0f, 0.0f};
    /// The surface's normal there; the world's up without a surface.
    math::vec3 normal{0.0f, 1.0f, 0.0f};
    /// Whether a surface is there.
    bool on_surface{};
};

/**
 * @struct defaults
 * @brief Provides default initialization and creation functions for various entities and assets.
 */
struct defaults
{
    /**
     * @brief Initializes default settings and assets.
     * @param ctx The context for initialization.
     * @return True if initialization was successful, false otherwise.
     */
    static auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Deinitializes default settings and assets.
     * @param ctx The context for deinitialization.
     * @return True if deinitialization was successful, false otherwise.
     */
    static auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Initializes default assets.
     * @param ctx The context for initialization.
     * @return True if initialization was successful, false otherwise.
     */
    static auto init_assets(rtti::context& ctx) -> bool;

    /**
     * @brief Creates an entity that draws one of the engine's built-in shapes, resting on the ground.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param name The shape's name ("Cube", "Capsule 2m", ...).
     * @return A handle to the created entity; empty when no built-in shape has that name.
     */
    static auto create_built_in_mesh_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;

    /**
     * @brief Whether a built-in shape is called @p name ("Cube", "Capsule 2m", ...).
     */
    static auto has_built_in_mesh(rtti::context& ctx, const std::string& name) -> bool;

    /// Where a drop at the screen position @p pos of @p cam lands: on the surface under it, else on the world's ground
    /// plane.
    static auto find_drop_placement(scene& scn, const camera& cam, const math::vec2& pos) -> drop_placement;

    /**
     * @brief Creates a prefab entity where a drop lands (find_drop_placement).
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param key The key of the prefab.
     * @param placement Where it lands; its bounds rest on the contact point.
     * @param align_to_surface When true, aligns the object to the surface's normal (otherwise stays upright).
     * @return A handle to the created entity.
     */
    static auto create_prefab_at(rtti::context& ctx,
                                 scene& scn,
                                 const std::string& key,
                                 const drop_placement& placement,
                                 bool align_to_surface = false) -> entt::handle;

    /**
     * @brief Creates a prefab entity at a specified position.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param key The key of the prefab.
     * @param pos The 3D position to place the prefab.
     * @return A handle to the created entity.
     */
    static auto create_prefab_at(rtti::context& ctx,
                                 scene& scn,
                                 const std::string& key,
                                 math::vec3 pos) -> entt::handle;

    /**
     * @brief Creates a prefab entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param key The key of the prefab.
     * @return A handle to the created entity.
     */
    static auto create_prefab_at(rtti::context& ctx,
                                 scene& scn,
                                 const std::string& key) -> entt::handle;
    /**
     * @brief The model a mesh entity gets: the mesh as LOD 0 and the mesh's own default materials.
     *        create_mesh_entity_at builds its entity from this; swapping the mesh of an existing
     *        entity uses it too, so both look the same.
     * @param ctx The context for creation.
     * @param key The key of the mesh.
     */
    static auto make_model_from_mesh(rtti::context& ctx, const std::string& key) -> model;
    /**
     * @brief Creates a mesh entity where a drop lands (find_drop_placement).
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param key The key of the mesh.
     * @param placement Where it lands; its bounds rest on the contact point.
     * @param align_to_surface When true, aligns the object to the surface's normal (otherwise stays upright).
     * @return A handle to the created entity.
     */
    static auto create_mesh_entity_at(rtti::context& ctx,
                                      scene& scn,
                                      const std::string& key,
                                      const drop_placement& placement,
                                      bool align_to_surface = false) -> entt::handle;

    /**
     * @brief Creates a mesh entity at a specified position.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param key The key of the mesh.
     * @param pos The 3D position to place the mesh.
     * @return A handle to the created entity.
     */
    static auto create_mesh_entity_at(rtti::context& ctx,
                                      scene& scn,
                                      const std::string& key,
                                      math::vec3 pos = {0.0f, 0.0f, 0.0f}) -> entt::handle;

    /**
     * @brief Creates a terrain entity: a flat terrain of the default layout on the engine's Standard material, centred
     * on @p pos. Terrain modifiers (Terrain Heightmap and the others) shape it.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param pos World position of the terrain's centre.
     * @return A handle to the created entity.
     */
    static auto create_terrain(rtti::context& ctx, scene& scn, math::vec3 pos = {0.0f, 0.0f, 0.0f}) -> entt::handle;

    /**
     * @brief Creates a light entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param type The type of light to create.
     * @param name The name of the light entity.
     * @return A handle to the created entity.
     */
    static auto create_light_entity(rtti::context& ctx, scene& scn, light_type type, const std::string& name)
        -> entt::handle;

    /**
     * @brief Creates a reflection probe entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param type The type of reflection probe to create.
     * @param name The name of the reflection probe entity.
     * @return A handle to the created entity.
     */
    static auto create_reflection_probe_entity(rtti::context& ctx, scene& scn, probe_type type, const std::string& name)
        -> entt::handle;

    /**
     * @brief Creates a camera entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param name The name of the camera entity.
     * @return A handle to the created entity.
     */
    static auto create_camera_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;

    /**
     * @brief Creates a post process volume entity carrying every post-process effect, all of them disabled.
     *
     * The effects are present so they are discoverable in the inspector; turn them on with
     * @ref apply_volume_preset or one by one.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param name The name of the post process volume entity.
     * @param mode Whether the volume affects the camera everywhere or only inside its bounds.
     * @return A handle to the created entity.
     */
    static auto create_volume_entity(rtti::context& ctx, scene& scn, const std::string& name, volume_mode mode = volume_mode::local) -> entt::handle;

    /**
     * @brief The scene's active global post process volume of the highest priority: where a post-process material
     * goes when no volume or camera is named. Empty when the scene has none.
     */
    static auto find_global_volume(scene& scn) -> entt::handle;
    /**
     * @brief Creates a UI document entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param name The name of the UI document entity.
     * @return A handle to the created entity.
     */
    static auto create_ui_document_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;
    /**
     * @brief Creates a Decal entity with @p decal_material, the engine's Default Decal when empty. Its size follows the
     * aspect of the material's first texture, so a texture laid on it is not stretched.
     */
    static auto create_decal_entity(rtti::context& ctx,
                                    scene& scn,
                                    const std::string& name,
                                    const asset_handle<material>& decal_material = {}) -> entt::handle;
    /**
     * @brief Places @p decal on the surface at @p point, projecting into it against @p normal: its height (Y) toward the
     * world's up where the surface is a wall, toward the world's forward where it is a floor or a ceiling, turned by
     * @p roll_degrees about the projection.
     */
    static void place_decal_on_surface(entt::handle decal, const math::vec3& point, const math::vec3& normal, float roll_degrees = 0.0f);
    /**
     * @brief Leaves a decal of @p decal_material, @p size metres wide and high, on the surface at @p point: it projects
     * into the surface against @p normal, turned by @p roll_degrees, fades out over @p fade_out seconds once
     * @p lifetime seconds are over and is removed then (a lifetime of 0 keeps it). It counts among the transient decals
     * (decal_component::max_transient_decals) and follows @p parent when that is valid.
     */
    static auto spawn_transient_decal(rtti::context& ctx,
                                      scene& scn,
                                      const asset_handle<material>& decal_material,
                                      const math::vec3& point,
                                      const math::vec3& normal,
                                      const math::vec2& size,
                                      float roll_degrees,
                                      float lifetime,
                                      float fade_out,
                                      entt::handle parent) -> entt::handle;
    /**
     * @brief Creates a Decal entity with @p decal_material on the surface under screen position @p pos of @p cam, or
     * on the ground plane when no surface is there: what dropping a Decal material in the Scene view does.
     */
    static auto create_decal_at(rtti::context& ctx,
                                scene& scn,
                                const asset_handle<material>& decal_material,
                                const camera& cam,
                                math::vec2 pos) -> entt::handle;

    /**
     * @brief Creates a text entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param name The name of the text entity.
     * @return A handle to the created entity.
     */
    static auto create_text_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;

    /**
     * @brief Creates a particle emitter entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param name The name of the particle emitter entity.
     * @return A handle to the created entity.
     */
    static auto create_particle_emitter_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;

    /// Creates an entity with a Line: a metre of strip along its X axis.
    static auto create_line_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;
    /// Creates an entity with a Trail, which follows it from then on.
    static auto create_trail_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;

    /**
     * @brief Creates a audio source entity.
     * @param ctx The context for creation.
     * @param scn The scene to create the entity in.
     * @param name The name of the audio source entity.
     * @return A handle to the created entity.
     */
    static auto create_audio_source_entity(rtti::context& ctx, scene& scn, const std::string& name) -> entt::handle;

    /**
     * @brief Quality presets for new scene creation (low = less expensive, high = more expensive).
     */
    enum class scene_preset
    {
        low,
        medium,
        high,
        showcase
    };

    /**
     * @brief Parse a preset name (low|medium|high|showcase; aliases: standard/default -> medium).
     * Empty string resolves to medium.
     */
    static auto parse_scene_preset(hpp::string_view value, scene_preset& out) -> bool;

    /// Stable string for logging / MCP / UI ("low", "medium", "high", "showcase").
    static auto scene_preset_to_string(scene_preset preset) -> const char*;

    /// Every scene preset, cheapest first.
    static auto get_scene_presets() -> const std::vector<scene_preset>&;

    /**
     * @brief Sets which post-process effects of a volume run, and their quality, for a preset.
     *
     * Every effect the volume carries is switched on or off explicitly, so the result does not depend on the
     * volume's previous state. Effects the volume does not carry are not added.
     * @param volume A volume entity, typically from @ref create_volume_entity.
     * @param preset The quality preset to apply.
     */
    static void apply_volume_preset(entt::handle volume, scene_preset preset);

    /**
     * @brief Creates a default 3D scene.
     * @param ctx The context for creation.
     * @param scn The scene to create.
     */
    static void create_default_3d_scene(rtti::context& ctx, scene& scn);

    /**
     * @brief Creates a 3D scene from a quality preset.
     * @param ctx The context for creation.
     * @param scn The scene to create.
     * @param preset The quality preset (low/medium/high).
     */
    static void create_scene_from_preset(rtti::context& ctx, scene& scn, scene_preset preset);


    /**
     * @brief Focuses a camera on a specified entity with a timed transition.
     * @param camera The camera to focus.
     * @param entities The entities to focus on.
     * @param duration The duration of the transition in seconds.
     */
    static void focus_camera_on_entities(entt::handle camera, 
                                        hpp::span<const entt::handle> entities,
                                        float duration = 0.0f);

    /**
     * @brief Focuses a camera on bounds with a timed transition.
     * @param camera The camera to focus.
     * @param bounds The bounding sphere to focus on.
     * @param duration The duration of the transition in seconds.
     * @param ease_func The easing function to apply (default is smooth_start_stop).
     */
    static void focus_camera_on_bounds(entt::handle camera, 
                                      const math::bsphere& bounds,
                                      float duration = 0.0f);

    /**
     * @brief Focuses a camera on bounds with a timed transition.
     * @param camera The camera to focus.
     * @param bounds The bounding box to focus on.
     * @param duration The duration of the transition in seconds.
     * @param ease_func The easing function to apply (default is smooth_start_stop).
     */
    static void focus_camera_on_bounds(entt::handle camera, 
                                      const math::bbox& bounds,
                                      float duration = 0.0f);

    /**
     * @brief Creates a default 3D scene for asset preview.
     * @tparam T The type of the asset.
     * @param ctx The context for creation.
     * @param scn The scene to create.
     * @param asset The asset to preview.
     * @param size The size of the preview.
     */

    struct asset_preview_result
    {
        entt::handle object;
        entt::handle camera;
    };
    template<typename T>
    static auto create_default_3d_scene_for_asset_preview(rtti::context& ctx,
                                                          scene& scn,
                                                          const asset_handle<T>& asset,
                                                          const usize32_t& size, bool focus_camera = true) -> asset_preview_result;


    template<typename T>
    static void focus_camera_on_3d_scene_for_asset_preview(rtti::context& ctx,
        const asset_preview_result& result);

    /**
     * @brief Creates a default 3D scene for editing.
     * @param ctx The context for creation.
     * @param scn The scene to create.
     */
    static void create_default_3d_scene_for_editing(rtti::context& ctx, scene& scn);

    /**
     * @brief Calculates the bounding box of an entity.
     * @param entity The entity to calculate the bounds for.
     * @return The bounding box of the entity.
     */
    static auto calc_bounds_global(entt::handle entity, int depth = -1) -> math::bbox;

    /**
     * @brief The bounding box of what the entity and its children down to @p depth draw, without the stand-in
     *        cube calc_bounds_global gives an entity with nothing to measure.
     * @return The box, or nullopt when nothing there has bounds (no model, a mesh still loading).
     */
    static auto calc_measured_bounds_global(entt::handle entity, int depth = -1) -> hpp::optional<math::bbox>;

    /**
     * @brief Calculates the bounding sphere of an entity.
     * @param entity The entity to calculate the bounds for.
     * @return The bounding sphere of the entity.
     */
    static auto calc_bounds_sphere_global(entt::handle entity, bool use_bbox_diagonal = true) -> math::bsphere;

private:
    /**
     * @brief Creates a default 3D scene for preview.
     * @param ctx The context for creation.
     * @param scn The scene to create.
     * @param size The size of the preview.
     * @return A handle to the created entity.
     */
    static auto create_default_3d_scene_for_preview(rtti::context& ctx, scene& scn, const usize32_t& size)
        -> entt::handle;

    /**
     * @brief Creates the post process volume of an asset preview scene, with only the effects a preview needs on.
     *
     * Previews render a couple of frames, so temporal effects (TAA, auto exposure, GI) never converge; only effects
     * that resolve within one frame are enabled.
     * @param ctx The context for creation.
     * @param scn The preview scene.
     * @param name The name of the volume entity.
     * @param mode Whether the volume affects the camera everywhere or only inside its bounds.
     * @return A handle to the created entity.
     */
    static auto create_default_volume_entity_for_preview(rtti::context& ctx, scene& scn, const std::string& name, volume_mode mode) -> entt::handle;

};

} // namespace unravel
