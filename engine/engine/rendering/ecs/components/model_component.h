#pragma once
#include <engine/animation/animation_pose.h>
#include <engine/ecs/components/basic_component.h>
#include <engine/rendering/model.h>
#include <engine/rendering/morph_targets.h>
#include <engine/rendering/render_change.h>
#include <engine/rendering/render_proxy.h>
#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>

#include <atomic>
#include <bitset>
#include <string>
#include <vector>
#include <unordered_map>
namespace unravel
{
class material;

/**
 * @brief Counts changes to the SET of models, and to the edits of them, that the per-frame
 * model walk cannot observe: a model or an activation appearing or disappearing, or a model
 * edited after the walk (model_component::touch). The cached caster lists and the records the
 * views cull from (model_render_records) both hang on it, so it moves for every model, one that
 * casts no shadow included.
 *
 * Lives in the registry context, so it dies with the scene - no global table, nothing to
 * prune. Consumers cache the value they last built from and rebuild when it differs.
 */
struct shadow_caster_revision
{
    uint64_t value{};
};

/// Bumps the scene's shadow_caster_revision. Shaped for an entt on_construct / on_destroy
/// sink (which is why the entity is unused); also called directly when a model's caster flags
/// change. Deliberately NOT overloaded: an overload set cannot be named in a sink connect<>.
void bump_shadow_caster_revision(entt::registry& registry, entt::entity entity);

/// The value of @p registry's shadow_caster_revision; 0 for a registry without one.
auto get_shadow_caster_revision(const entt::registry& registry) -> uint64_t;

/**
 * @brief The surfaces GI keeps for a model drawn by a pose override, in place of the drawn model's: submeshes of a mesh
 *        without bones, each at a world matrix of its own. A broken object gives the parts that still stand whole.
 */
struct pose_override_gi
{
    /// One placed submesh of the mesh.
    struct part
    {
        uint32_t submesh{0};
        math::mat4 world{1.0f};
    };
    /// The mesh, with a distance field and cards for each submesh, and the id GI keeps them by.
    std::shared_ptr<mesh> gi_mesh;
    hpp::uuid uid;
    std::vector<part> parts;
};

/**
 * @brief A morph target weight a model sets, by the target's name. A target the model sets none for keeps the mesh's
 *        default weight.
 */
struct morph_weight
{
    std::string name;
    float weight{0.0f};

    friend auto operator==(const morph_weight& lhs, const morph_weight& rhs) -> bool = default;
};

/**
 * @class model_component
 * @brief Class that contains core data for meshes.
 */
/// Whether decals draw on a model. The values are saved: append only.
enum class decal_receive : uint8_t
{
    /// Every model but a skinned one: a decal fixed in the world slides on a moving character.
    automatic,
    on,
    off,
};

class model_component : public component_crtp<model_component, owned_component>
{
public:
    /// Indexed dirty flags for this model's render state. The slots are unravel::dirty_ids,
    /// the same ones transform_component uses: the transform's copy says where a model IS,
    /// this one what it renders as.

    /**
     * @brief Marks every consumer of this model's render state dirty, bumps the scene's
     * shadow_caster_revision because what it is culled by may have changed, and records @p reasons
     * (render_change aspects) for the next update_change_stamps.
     *
     * Hides basic_component::touch(), which is an empty function, so the flag setters that
     * already call it gain the signal. Name hiding is enough here: every caller is a member
     * of this class or holds a model_component. A caller that does not know what it changed
     * passes nothing: every aspect.
     */
    void touch(render_change::mask reasons = render_change::all);

    /// @see transform_component::is_dirty(uint8_t)
    auto is_dirty(uint8_t id) const noexcept -> bool;
    void set_dirty(uint8_t id, bool dirty) noexcept;

    /**
     * @brief Called when the component is created.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_create_component(entt::registry& r, entt::entity e);

    /**
     * @brief Called when the component is destroyed.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_destroy_component(entt::registry& r, entt::entity e);

    /**
     * @brief Sets whether the model is enabled.
     * @param enabled True if the model is enabled, false otherwise.
     */
    void set_enabled(bool enabled);
    /**
     * @brief Sets whether the model casts shadows.
     * @param cast_shadow True if the model casts shadows, false otherwise.
     */
    void set_casts_shadow(bool cast_shadow);

    /// Whether decals draw on the model: Auto (every model but a skinned one), On or Off.
    void set_decal_receive(decal_receive mode);
    auto get_decal_receive() const -> decal_receive;
    /// Whether decals draw on the model now: On, or Auto while it is not skinned.
    auto receives_decals() const -> bool;

    /// The value the model writes into the post-process mask, 1 to 255, which post-process materials read (Scene
    /// Texture Custom Mask and Custom Depth, Run Where Mask); 0 leaves it out.
    void set_post_process_mask(int value);
    auto get_post_process_mask() const -> int;

    /// Where the model's surfaces of the translucency pass draw among the view's translucent draws: a lower value draws
    /// first (further back), on the scale particle emitters use; equal values draw far to near.
    void set_sort_priority(int value);
    auto get_sort_priority() const -> int;

    /// The morph target weights the model sets, by target name. Scene data: saved, overridden in prefabs by name.
    auto get_morph_weights() const -> const std::vector<morph_weight>&;
    /// Replaces them; an entry whose weight is not a finite number is left out, and so is a name listed before.
    void set_morph_weights(const std::vector<morph_weight>& weights);

    /// The weight the model sets for the target @p name, or nullopt when it keeps the mesh's default.
    auto find_morph_weight(hpp::string_view name) const -> hpp::optional<float>;

    /// Sets the weight of the target @p name. Unclamped: past 1 exaggerates the shape, below 0 inverts it. A weight that
    /// is not a finite number is ignored: the deform pass could not scale it.
    void set_morph_weight(hpp::string_view name, float weight);

    /// Forgets the weight of the target @p name, which then keeps the mesh's default.
    void clear_morph_weight(hpp::string_view name);

    /// Every target back to the mesh's default weight.
    void reset_morph_weights();

    /// Changes whenever a weight changes; the deform pass compares it. Versions are unique across models, so streams
    /// kept for one model never match another's weights.
    auto get_morph_weights_version() const -> uint64_t;

    /// One weight for each target of @p targets, in their order: the model's, or the target's default.
    void resolve_morph_weights(const morph_target_data& targets, std::vector<float>& weights) const;

    /**
     * @brief Sets the weight of every target of @p targets that one of @p curves keys: @p curves sorted by id (an
     *        animation pose's), matched through @p curve_targets (make_morph_curve_targets of the same targets). A target
     *        no curve keys keeps its weight, so a script's weight stays until a clip keys that target. The weights are
     *        set in the targets' order.
     */
    void apply_morph_curves(const std::vector<animation_curve_value>& curves,
                            const std::vector<morph_curve_target>& curve_targets,
                            const morph_target_data& targets);

    /// The morph targets of the model's mesh (its first LOD) once it is loaded; null without them.
    auto get_morph_targets() const -> std::shared_ptr<const morph_target_data>;

    /// The streams the morph deform pass wrote for the model this frame, or null while it draws its mesh at rest.
    auto get_morph_deform_binding() const -> const morph_deform_binding*;
    /// Set by the morph deform pass, which owns the streams; an empty binding draws the mesh at rest.
    void set_morph_deform_binding(const morph_deform_binding& binding);
    /// Whether the morph deform pass has anything to do for the model this frame: its weights move its mesh, as
    /// update_world_bounds last found, or its draws still read streams.
    auto needs_morph_deform() const noexcept -> bool;

    /**
     * @brief Sets whether the model is static. Skinned models are never static: the armature build makes them dynamic
     * and a mesh without bones gives back what this call asked for.
     * @param is_static True if the model is static, false otherwise.
     */
    void set_static(bool is_static);

    /**
     * @brief Checks if the model is enabled.
     * @return True if the model is enabled, false otherwise.
     */
    auto is_enabled() const -> bool;

    /**
     * @brief Checks if the model casts shadows.
     * @return True if the model casts shadows, false otherwise.
     */
    auto casts_shadow() const -> bool;

    /**
     * @brief Checks if the model is static.
     * @return True if the model is static, false otherwise.
     */
    auto is_static() const -> bool;

    /**
     * @brief Gets the model.
     * @return A constant reference to the model.
     */
    auto get_model() const -> const model&;

    /**
     * @brief Sets the model.
     * @param model The model to set.
     */
    void set_model(const model& model);

    /**
     * @brief Draws @p drawn in place of the model, its bones placed by set_pose_override_bones rather than by node
     *        entities: what a broken destructible shows. Never saved: get_model() keeps returning the model, and its
     *        material edits reach the drawn model's slots of the same index.
     */
    void set_pose_override(const model& drawn);
    /// World matrices of the drawn model's bones, bone i of its first LOD's skin. They reach the next pose refresh.
    void set_pose_override_bones(const std::vector<math::mat4>& bones);
    /// The surfaces GI keeps while the pose override draws: @p parts of @p gi_mesh, kept by GI as @p uid. None until
    /// set, and none again with the next override.
    void set_pose_override_gi(const std::shared_ptr<mesh>& gi_mesh,
                              const hpp::uuid& uid,
                              const std::vector<pose_override_gi::part>& parts);
    /// What set_pose_override_gi gave, or null: without a pose override GI keeps the drawn model's own surfaces.
    auto get_pose_override_gi() const -> const pose_override_gi*;
    /// Draws the model again.
    void clear_pose_override();
    auto has_pose_override() const noexcept -> bool;
    /// What is drawn: the pose override's model while there is one, else the model. Render paths read this.
    auto get_drawn_model() const -> const model&;

    /**
     * @brief Assigns the shared material asset for a slot.
     *
     * Materials are resolved live at submit time and cannot move geometry, so this skips
     * the pose, proxy and bounds invalidation @ref set_model performs. Prefer it over the
     * get_model / mutate / set_model round trip, which copies the whole model twice and
     * forces a redundant armature refresh.
     * @param material The material asset to assign.
     * @param index The material slot index.
     */
    void set_shared_material(const asset_handle<material>& material, uint32_t index);

    /**
     * @brief Gets the material instance of a slot: this model's overrides of the slot's shared material.
     */
    auto get_material_instance(uint32_t index) const -> const material_instance&;

    /**
     * @brief Overrides one property of a slot's shared material for this model only.
     * @param index The material slot index.
     * @param property The reflected property id of the material type (for example "base_color"_hs).
     * @param value The value; it must convert to the property's type.
     * @return False when the slot's shared material has no such property or the value does not convert to it.
     */
    auto set_material_instance_value(uint32_t index, entt::id_type property, const entt::meta_any& value) -> bool;

    /**
     * @brief Drops one override of a slot's material instance: the property follows the shared material again.
     */
    void revert_material_instance_value(uint32_t index, entt::id_type property);

    /**
     * @brief Drops every override of a slot's material instance: the slot draws like its shared material.
     */
    void revert_material_instance(uint32_t index);

    /**
     * @brief Overrides parameter @p name of a slot's graph material for this model only
     * (material_instance::set_graph_parameter).
     * @return False when the slot's shared material is not a graph material with such a parameter.
     */
    auto set_material_instance_parameter(uint32_t index, const std::string& name, const math::vec4& value) -> bool;

    /**
     * @brief Overrides texture node @p name of a slot's graph material for this model only
     * (material_instance::set_graph_texture).
     * @return False when the slot's shared material is not a graph material with such a texture node.
     */
    auto set_material_instance_texture(uint32_t index, const std::string& name, const asset_handle<gfx::texture>& texture)
        -> bool;

    /// Drops the override of graph parameter or texture node @p name of a slot's material instance.
    void revert_material_instance_graph_value(uint32_t index, hpp::string_view name);

    /**
     * @brief Brings the resolved materials of the material instances up to date (see
     * model::update_material_instances); the model system calls it once a frame.
     */
    void update_material_instances();

    /**
     * @brief Gets the submesh transforms.
     * @return A constant reference to the submesh pose structure.
     */
    auto get_submesh_transforms() const -> const submesh_pose_mat4&;

    /**
     * @brief Gets the armature entities.
     * @return A constant reference to the vector of armature entity handles.
     */
    auto get_armature_entities() const -> const std::vector<entt::handle>&;
    auto get_armature_by_index(size_t index) const -> entt::handle;
    
    /**
     * @brief Gets armature index by name using cached lookup (O(1)).
     * @param node_name The name of the node to find.
     * @return The index of the armature node, or -1 if not found.
     */
    auto get_armature_index_by_name_cached(const std::string& node_name) const -> int;
    /**
     * @brief Index of the armature node whose name matches `node_name` once both drop their
     * namespace (see get_name_without_namespace), or -1 when no node or several do.
     */
    auto get_armature_index_by_base_name_cached(const std::string& node_name) const -> int;
    /**
     * @brief Changes whenever the armature entity set changes, so caches keyed by armature
     * index (animation clip bindings, layer masks) know to rebuild.
     */
    auto get_armature_version() const noexcept -> uint64_t;
    
    auto get_skinning_transforms() const -> const std::vector<pose_mat4>&;
    /**
     * @brief Changes whenever the skinning palettes (get_skinning_transforms) change. Stamps are unique across
     * components, so palettes with the same stamp are the same palettes; 0 before the model was ever posed.
     */
    auto get_skinning_pose_stamp() const noexcept -> uint64_t;
    /// The stamp of the previous-frame palettes (get_prev_skinning_transforms), 0 while there are none.
    auto get_prev_skinning_pose_stamp() const noexcept -> uint64_t;
    /**
     * @brief Where the palettes changed from the stamp before the current one, when the bones of a pose override
     * (set_pose_override_bones) moved and the palettes kept their layout; null otherwise. The palette buffer packs only
     * those bones of rows it keeps.
     */
    auto get_skinning_changes() const noexcept -> const skinning_palette_changes*;

    /**
     * @brief Updates the armature of the model.
     * @param created_roots When not null, receives the roots of the node entities the build
     * created (the nodes no existing child of the owner provided).
     */
    auto init_armature(bool force, std::vector<entt::handle>* created_roots = nullptr) -> bool;

    /**
     * @brief Gives the model its mesh's default materials once the mesh loads, when it was made
     * while the mesh was still loading (model::set_default_materials_pending).
     */
    void resolve_pending_default_materials();

    /**
     * @brief Gives the model its pending default materials and its armature. It creates the node entities, so it never
     * runs in parallel. A step added here needs its question in needs_init, or the frame's update never runs it.
     */
    void init(bool recreate_armature);

    /**
     * @brief Whether init has anything to do now, without recreating the armature.
     *
     * Only reads the model and never waits, so a frame asks its models in parallel and calls init for the few that
     * need it. A mesh still loading answers true: init waits for it.
     */
    auto needs_init() const -> bool;

    /**
     * @brief Whether the mesh changed since the armature was built: the next init_armature
     * rebuilds it and sorts the old mesh's node entities into kept and stale.
     */
    auto is_armature_rebuild_pending() const -> bool;

    /**
     * @brief Runs the rebuild a mesh change left pending now instead of in the next frame update.
     * @return The roots of the node entities the rebuild created.
     */
    auto rebuild_armature() -> std::vector<entt::handle>;

    /**
     * @brief Takes the node entities only a previous mesh used: the roots of the subtrees the
     * current mesh no longer binds. A subtree that also holds anything else, such as a child
     * added under a node, is not among them.
     *
     * The caller removes them: edit mode through an undoable delete, play mode directly.
     * @return The valid stale roots; the list is empty afterwards.
     */
    auto take_stale_armature_entities() -> std::vector<entt::handle>;
    /// Whether take_stale_armature_entities has anything to look at.
    auto has_stale_armature_entities() const noexcept -> bool;

    /**
     * @brief Refreshes pose-derived render data: submesh/bone poses, cached world-space
     * render-proxy bounds and skinning palettes.
     *
     * Two gates keep this cheap:
     *  - Visibility: models not consumed by any view (camera/shadow) recently skip both the
     *    dirty scan and the refresh entirely (O(1)). Whole-model culling stays valid because
     *    update_world_bounds switches to the conservative grow-only culling bounds anchored
     *    to the root bone, which never depend on fresh proxies. When those bounds enter a
     *    frustum the model is drawn conservatively (stale proxies withheld), which marks it
     *    used and un-gates the full refresh on the next frame - a wrong skip self-heals in
     *    one frame and can never permanently hide a model. model_system closes that frame for
     *    a model that moved while gated (see track_stale_pose).
     *  - Change-driven: visible models early-out when no armature entity transform changed
     *    since the last refresh (dirty_ids::model_pose bit-scan).
     *
     * @return True when the refresh changed the pose (a bone or submesh node moved, or the submeshes were mapped
     *         differently); false when it was skipped, no mesh is loaded, or it rebuilt the same pose, forced or not
     *         (animation and an IK pass rewriting the same final pose every frame, the same model set again).
     */
    auto update_armature() -> bool;

    /**
     * @brief Keeps the pose's owner mirror (submesh_pose_mat4::is_owner_mirrored) with a model that moved while the
     * visibility gate kept the rest of its pose: a shadow map or a view that reaches the model this frame draws the
     * submeshes its owner places by the owner's current matrix. Call after update_armature, which sets it otherwise.
     *
     * @param world_transform The model's current world matrix.
     */
    void follow_owner_mirror(const math::mat4& world_transform) noexcept;

    /**
     * @brief Whether the last update_armature skipped the refresh at the visibility gate and the model has moved since
     * the gate closed, so its pose lags the model by more than an animation frame.
     *
     * @param is_moved The model moved this frame, by its own transform or a parent's.
     * @return True while the caller should watch for the model entering a view (take_stale_view_entry).
     */
    auto track_stale_pose(bool is_moved) noexcept -> bool;

    /**
     * @brief Whether a model that track_stale_pose reports has just entered a view, which a caller answers by forcing a
     * refresh (mark_pose_dirty, update_armature). True once per entry: a model that stays in view undrawn (render mask,
     * under its minimum screen size) keeps the visibility gate's saving even while it moves.
     *
     * @param is_in_view The conservative world bounds are in a camera's frustum this frame.
     */
    auto take_stale_view_entry(bool is_in_view) noexcept -> bool;

    /**
     * @brief Forces the next update_armature call to run a full refresh even when no
     * armature transform is dirty (armature rebuilds, submesh entry settings edits).
     */
    void mark_pose_dirty() noexcept;

    /**
     * @brief Sets the armature entities.
     * @param submesh_entities A vector of handles to the armature entities.
     */
    void set_armature_entities(const std::vector<entt::handle>& submesh_entities);

    /**
     * @brief Gets the pose-aware world-space bounding box for this model.
     *
     * Static mesh bounds transformed to world space, unioned with the cached pose bounds
     * (node-attached submesh placements and skinned geometry). Refreshed every frame by
     * model_system::on_frame_before_render, before any render path runs. This is the ONLY
     * box that is valid for culling.
     */
    auto get_world_bounds() const -> const math::bbox&;

    void update_world_bounds(const math::transform& world_transform);

    /**
     * @brief Gets the bind-pose local bounding box of the mesh asset for a given LOD.
     *
     * NEVER use this for culling: it does not track node or bone animation. It is only
     * meaningful for authoring tools (placement helpers, bounds gizmos).
     */
    auto get_local_bounds(uint32_t lod_index) const -> const math::bbox&;

    /**
     * @brief Retained render proxies: cached world-space per-submesh bounds (including
     * animated bounds for skinned submeshes) refreshed alongside the pose data.
     */
    auto get_render_proxies() const -> const submesh_render_proxies&;

    /// The render proxies while their boxes hold what they are of: null while they are out of date (the pose refresh is
    /// skipped off-screen) and while the materials' offsets or the morph weights grow the model's box, which leaves the
    /// submeshes' own as they are.
    auto find_current_proxies() const -> const submesh_render_proxies*;

    /**
     * @brief Convenience: builds the submit extras referencing the retained proxy data.
     * @param shadow_pass True when the submit target is a shadow pass.
     */
    auto get_submit_extras(bool shadow_pass = false) const -> model_submit_extras;

    void set_last_render_frame(uint64_t frame);
    auto is_newly_created() const noexcept -> bool;
    auto get_last_render_frame() const noexcept -> uint64_t;
    auto was_used_last_frame() const noexcept -> bool;

    /**
     * @brief Global request window for velocity (motion vector) state recording. The deferred
     * pipeline requests recording on every camera run that produces the velocity buffer;
     * recording decays two frames after the last request, so the feature-off CPU cost is zero.
     */
    static void request_velocity_recording(uint32_t frame);
    static auto is_velocity_recording_active(uint32_t frame) -> bool;

    /**
     * @brief Promotes the previous-frame motion state (world matrix, submesh pose, skinning
     * palettes) exactly once per render frame. Must run BEFORE update_armature refreshes the
     * pose caches (the caches still hold last frame's values at that point). Guarded against
     * a host's multiple before-render invocations per frame (scene and game views,
     * thumbnails) by a render-frame stamp.
     * @param transform_moved The consumed transform_component velocity dirty bit.
     */
    void record_velocity_state(uint32_t frame, const math::mat4& current_world, bool transform_moved);

    /**
     * @brief ORs additional motion evidence into this frame's mover flag (e.g. an armature
     * pose refresh that ran without the owner transform changing), and palettes that differ from the previous
     * frame's. Safe to call repeatedly.
     */
    void mark_motion(bool moved);

    /// True when this model moved since the last rendered frame (its transform, its pose or its palettes) and
    /// should be drawn into the velocity buffer with per-object motion.
    auto has_motion() const -> bool;

    /**
     * @brief Brings the change stamps up to render frame @p frame: @p changes (the frame's placement and pose
     * changes, from model_system), what the setters recorded since the last call (touch), a mesh that finished
     * loading or was replaced in place (geometry), and the material aspects whose revisions moved. Called once per
     * frame per model by model_system, from the model's own task.
     */
    void update_change_stamps(uint64_t frame, render_change::mask changes);
    /// When each render_change aspect of this model last changed; render_interest says what a system reads.
    auto get_change_stamps() const noexcept -> const render_change_stamps&;
    auto get_prev_world_transform() const -> const math::mat4&;
    /// Last frame's submesh_pose_mat4::transforms of get_submesh_transforms (submesh_pose_mat4::get_previous_transform).
    auto get_prev_submesh_transforms() const -> const std::vector<math::mat4>&;
    auto get_prev_skinning_transforms() const -> const std::vector<pose_mat4>&;

    auto is_skinned() const -> bool;
    auto get_bind_pose() const -> const animation_pose&;

    /**
     * @brief Armature root entity (first node of the imported skeleton hierarchy).
     */
    auto get_armature_root_entity() const -> entt::handle;

    /**
     * @brief Local rotation of the armature root (used for root motion / IK remapping).
     */
    auto get_facing_adjustment_rotation() const -> math::quat;

    /**
     * @brief Gets the per-view LOD data for a specific camera/view.
     * Creates a new entry if this is the first access from this view.
     * @param cam The camera of the view; null reads a scratch entry no view keeps.
     * @param current_frame Current render frame number for tracking access.
     * @return Reference to the LOD data for this view.
     */
    auto get_lod_data_for_camera(const camera& cam, uint64_t current_frame) -> lod_data&;

    /**
     * @brief Picks the level of detail the model draws in @p cam's view, which its bounds are in this frame.
     *
     * Asked only for the models in a view: one that comes into it takes its level at once, since nobody saw the one it
     * had, and only a model that was there lately fades to another (model::get_lod_transition_time). The fade advances
     * by @p dt once a frame, however many runs of the frame cull for the camera.
     * @return The view's LOD data, or null when the model does not draw there (model::calculate_lod_data).
     */
    auto update_view_lod(const camera& cam, uint64_t frame, float dt) -> const lod_data*;
    
    /**
     * @brief Cleans up stale per-view LOD data entries that haven't been accessed recently.
     * Call this periodically (e.g., once per frame) to prevent unbounded growth.
     * @param current_frame Current render frame number.
     * @param max_frames_inactive Maximum frames since last access before cleanup (default: 120 = ~2 seconds at 60fps).
     */
    void cleanup_stale_lod_data(uint64_t current_frame, uint64_t max_frames_inactive = 120);

private:
    /// What init_armature has to do for the model as it is now.
    struct armature_work
    {
        /// The mesh has no bones: the static flag create_armature took for a skinned one is given back.
        bool restores_static{false};
        /// The mesh's nodes are not there yet (create_armature).
        bool creates{false};
        /// The mesh binds no node: every node the previous mesh bound becomes stale (settle_previous_armature).
        bool settles{false};
    };
    /// The work for the first LOD's mesh, null without one.
    auto find_armature_work(const mesh* first_lod) const -> armature_work;
    auto create_armature(std::vector<entt::handle>* created_roots) -> bool;
    /// Whether skinning_pose_ holds a matrix for every bone of each of @p palettes.
    auto has_skinning_layout(const std::vector<bone_palette>& palettes) const -> bool;

    /// The body of update_armature once its gate passed, on the model's first LOD mesh.
    auto refresh_armature_pose(const mesh& render_mesh) -> bool;
    /// Gives skinning_pose_ a new stamp: call after every write of it.
    void touch_skinning_pose();
    /// Empties the palettes, with a new stamp.
    void clear_skinning_pose();
    /// Empties the previous-frame palettes; the next velocity record copies the current ones.
    void clear_prev_skinning_pose();

    /// The body of update_world_bounds, on the model's first LOD mesh.
    void refresh_world_bounds(const mesh& render_mesh, const math::transform& world_transform);

    /// The box of the model's pose (world_bounds_) and its captures, before the materials grow it.
    void compute_world_bounds(const mesh& render_mesh, const math::transform& world_transform);

    /// Grows world_bounds_ by how far the World Position Offset of the model's materials moves a vertex at most.
    void grow_world_bounds_by_offsets();

    /// How far the World Position Offset of the model's materials moves a vertex at most (graph_material).
    auto find_offset_bounds_padding() const -> float;

    /// Grows world_bounds_ by how far the active morph target weights move a vertex of @p render_mesh at most.
    void grow_world_bounds_by_morphs(const mesh& render_mesh, const math::transform& world_transform);

    /// Works out what the weights do to a mesh with @p targets (none without a mesh): morph_padding_local_ and is_morphed_,
    /// again only when the weights or the targets change.
    void refresh_morph_state(const std::shared_ptr<const morph_target_data>& targets);

    /// Ends a pending rebuild: the previous mesh's nodes the current armature does not bind
    /// again become stale.
    void settle_previous_armature();

    /**
     * @brief Rebuilds the armature name-to-index cache.
     * Called automatically when armature entities are set.
     */
    void rebuild_armature_cache();

    /**
     * @brief Indicates if the model is enabled.
     */
    bool enabled_ = true;

    /**
     * @brief Indicates if the model is static.
     */
    bool static_ = true;

    /// static_ is false only because the mesh is skinned; set_static clears this as the caller's own choice.
    bool is_dynamic_for_skinning_ = false;

    /**
     * @brief Indicates if the model casts shadows.
     */
    bool casts_shadow_ = true;
    decal_receive decal_receive_ = decal_receive::automatic;
    uint8_t post_process_mask_ = 0;
    int32_t sort_priority_ = 0;

    /// See get_morph_weights.
    std::vector<morph_weight> morph_weights_;
    /// See get_morph_weights_version.
    uint64_t morph_weights_version_ = 0;
    /// See get_morph_deform_binding. Not owned: the morph deform pass releases the streams.
    morph_deform_binding morph_deform_{};
    /// Sets the weight of the target @p name, which must be finite, looking at entry @p expected of the weights first.
    /// @return Its entry.
    auto set_morph_weight_entry(hpp::string_view name, float weight, size_t expected) -> size_t;
    /// Records a weight change: a new version and a pose change for the systems that cache the model's shape.
    void on_morph_weights_changed();

    /**
     * @brief The model object.
     */
    model model_;

    /// A model drawn in place of model_ with bones from set_pose_override_bones. Not saved; a copied component starts
    /// without one.
    struct pose_override
    {
        model drawn;
        std::vector<math::mat4> bones;
        pose_override_gi gi;
    };
    std::shared_ptr<pose_override> pose_override_;
    /// The model drawn: pose_override_'s, else model_.
    auto get_drawn_model_mutable() -> model&;
    /// Copies the material instance of slot @p index to the drawn model, while it is another.
    void mirror_material_instance(uint32_t index);

    /// See the is_dirty / set_dirty pair above, unravel::dirty_ids and ALL_CONSUMERS_DIRTY.
    std::bitset<32> render_dirty_{ALL_CONSUMERS_DIRTY};

    /**
     * @brief Vector of handles to the armature entities.
     */
    std::vector<entt::handle> armature_entities_;

    /// The node entities the armature bound before a mesh change, until the rebuild sorts them.
    std::vector<entt::handle> previous_armature_entities_;
    /// Roots of the node subtrees only a previous mesh used; see take_stale_armature_entities.
    std::vector<entt::handle> stale_armature_entities_;
    /// Set by a mesh change, cleared once the armature was rebuilt for the new mesh.
    bool armature_rebuild_pending_{false};

    /**
     * @brief Cached name-to-index mapping for fast armature lookup.
     * Rebuilt automatically when armature_entities_ changes.
     */
    std::unordered_map<std::string, size_t> armature_name_to_index_;
    /// Armature indices by name without namespace; a name several nodes share maps to no node.
    std::unordered_map<std::string, size_t> armature_base_name_to_index_;

    /// Bumped by set_armature_entities; see get_armature_version.
    uint64_t armature_version_{1};

    /**
     * @brief Bind pose or reference pose.
     */
    animation_pose bind_pose_;
    /**
     * @brief Vector of bone transforms.
     */
    pose_mat4 bone_pose_;

    /**
     * @brief Vector of submesh transforms.
     */
    submesh_pose_mat4 submesh_pose_;

    /**
     * @brief Skinning pose per palette
     */
    std::vector<pose_mat4> skinning_pose_;
    /// See get_skinning_pose_stamp: every write of skinning_pose_ takes a new one (touch_skinning_pose).
    uint64_t skinning_pose_stamp_{0};
    /// See get_skinning_changes: valid while its to_stamp is skinning_pose_stamp_.
    skinning_palette_changes skinning_changes_;
    /// The mesh whose bind data skinning_pose_ was built with: only the same mesh's palettes are rebuilt in part.
    const mesh* skinning_mesh_{nullptr};

    /**
     * @brief Retained render proxies (cached world-space per-submesh bounds).
     * Refreshed together with the pose data so culling always matches the drawn pose.
     */
    submesh_render_proxies render_proxies_;

    /**
     * @brief World bounds
     */
    math::bbox world_bounds_;

    /// What world_bounds_ grew by for the World Position Offset of the model's materials: while above zero, submeshes
    /// are culled by that box alone, as their own boxes do not grow.
    float offset_bounds_padding_{};

    /// What world_bounds_ grew by for the active morph weights, in world units: while above zero, submeshes are culled
    /// by that box alone, as their own boxes hold each target alone at weight 1.
    float morph_bounds_padding_{};
    /// What refresh_morph_state last found: how far the weights move a vertex at most, in the mesh's units, and whether
    /// they move any (needs_morph_deform); with the targets and the weights version it is for.
    float morph_padding_local_{};
    bool is_morphed_{false};
    std::weak_ptr<const morph_target_data> morph_state_targets_;
    uint64_t morph_state_version_{0};

    /**
     * @brief Tight pose bounds (world pose union) captured in owner-local space at the last
     * full pose refresh. Visible-but-idle frames (proxies valid, nothing moved) re-anchor
     * this to the owner's current world transform so culling stays tight for free.
     */
    math::bbox pose_local_bounds_;

    /**
     * @brief Conservative culling bounds in bounds-anchor space (see bounds_anchor_).
     * Grow-only union of every tight pose bound observed while the model was visible,
     * seeded on the first refresh. This is what whole-model culling uses when the pose
     * refresh is skipped (off-screen gate): it never depends on fresh proxies, so a model
     * whose animation moves it into view is always re-discovered by the frustum test.
     * Reset when the mesh or armature entity set changes.
     */
    math::bbox culling_bounds_local_;

    /**
     * @brief Anchor entity for culling_bounds_local_: the topmost bone of the armature
     * (root motion baked into bone animation moves this), or null to fall back to the
     * owner transform for boneless armatures.
     */
    entt::handle bounds_anchor_;

    /**
     * @brief render_proxies_.version at the time the bounds captures above were taken. Used
     * to detect whether update_world_bounds sees fresh proxies or must re-anchor a capture.
     */
    uint64_t captured_proxies_version_{~0ULL};

    /**
     * @brief True when a pose refresh was skipped while armature transforms may have
     * changed (off-screen gate). Submit paths then get null proxies and fall back to
     * conservative per-submesh behavior until the next full refresh clears this.
     */
    bool render_proxies_stale_{false};

    /// The model moved since the visibility gate closed (track_stale_pose).
    bool has_moved_while_stale_{false};

    /// The gated model was in a view when last asked (take_stale_view_entry).
    bool is_stale_pose_in_view_{false};

    /**
     * @brief Last frame this model was rendered.
     */
    uint64_t last_render_frame_{};

    /**
     * @brief Forces a full pose refresh on the next update_armature call regardless of
     * transform dirtiness. Starts true so the first update always populates the proxies.
     */
    bool pose_dirty_{true};

    /**
     * @brief Per-camera LOD state map.
     * Key: view identifier (camera pointer as uintptr_t)
     * Value: LOD state and last access frame for that camera
     * Automatically cleaned up when cameras become stale.
     */
    std::unordered_map<uintptr_t, per_camera_lod_state> per_camera_lod_data_;

    /// The LOD state of @p cam's view, made at its first use, and marked as used in @p frame.
    auto get_view_lod_state(const camera& cam, uint64_t frame) -> per_camera_lod_state&;

    /**
     * @brief Velocity (motion vector) state: what the PREVIOUS frame rendered with.
     * prev_world_/prev_submesh_transforms_ feed u_prev_world in the velocity pass and
     * prev_skinning_pose_ the previous bone palettes (skinning_palette_buffer); recorded_world_
     * is the two-slot staging for the world matrix (transforms are already this frame's value
     * at promotion time, unlike the pose caches).
     */
    math::mat4 prev_world_{1.0f};
    math::mat4 recorded_world_{1.0f};
    /// Empty once the submeshes name other transforms than last frame's.
    std::vector<math::mat4> prev_submesh_transforms_;
    /// The submesh_render_proxies::version of the pose they are of: they are copied again only once it differs.
    uint64_t prev_submesh_transforms_version_{0};
    std::vector<pose_mat4> prev_skinning_pose_;
    /// The stamp of the palettes prev_skinning_pose_ holds: they are copied again only once the stamps differ.
    uint64_t prev_skinning_pose_stamp_{0};

    /// Render frame of the last velocity promotion (multi-invoke guard).
    uint32_t velocity_state_frame_{0};

    /// False until the first promotion after (re-)enabling recording: the first frame uses
    /// prev = current so a spawn/stream-in never claims bogus motion.
    bool velocity_initialized_{false};

    /// This model moved since the last rendered frame.
    bool has_motion_{false};

    /// See update_change_stamps. Every aspect starts pending, so a new model stamps them all on its first update.
    render_change_stamps change_stamps_;
    render_change::mask pending_changes_{render_change::all};
    /// The material change keys per aspect and the loaded LOD meshes the stamps were last brought up to.
    render_change_values materials_change_keys_{};
    uint64_t geometry_key_{0};

    /// Last render frame (+1, 0 = never) any pipeline requested velocity recording for.
    static std::atomic<uint32_t> velocity_recording_request_frame_;
};

struct bone_component : public component_crtp<bone_component>
{
    uint32_t bone_index{};
};

/**
 * @struct submesh_entry
 * @brief Per-submesh render settings authored on the armature node entity that owns the submesh.
 */
struct submesh_entry
{
    /// Runtime index into the mesh submesh array. Re-resolved from the mesh asset on armature
    /// init; not stable across reimports (use stable_id for persistent references).
    uint32_t submesh_index{0};

    /// Import-stable submesh id (see mesh::submesh::stable_id). 0 = unknown; falls back to
    /// index-based matching during migration of legacy data.
    uint32_t stable_id{0};

    /// Whether this submesh instance casts shadows.
    bool casts_shadow{true};

    /// Whether this submesh instance is rendered at all.
    bool enabled{true};
};

struct submesh_component : public component_crtp<submesh_component>
{
    /// Per-submesh render settings for the submeshes affected by this node.
    /// Rebuilt from the mesh asset on armature init (see rebuild_submesh_entries), so the
    /// entry list itself is derived data - only the per-entry settings are authored.
    std::vector<submesh_entry> entries{};

    /**
     * @brief Migrates legacy serialized data that only stored bare submesh indices.
     * Creates default-valued entries for @p legacy_indices when no entries were loaded.
     */
    void migrate_legacy_indices(const std::vector<uint32_t>& legacy_indices)
    {
        if(!entries.empty() || legacy_indices.empty())
        {
            return;
        }

        entries.reserve(legacy_indices.size());
        for(uint32_t index : legacy_indices)
        {
            submesh_entry entry;
            entry.submesh_index = index;
            entries.emplace_back(entry);
        }
    }
};

} // namespace unravel
