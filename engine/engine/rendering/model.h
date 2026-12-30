#pragma once
#include <engine/engine_export.h>

#include <base/basetypes.hpp>

#include <engine/assets/asset_handle.h>

#include "gpu_program.h"
#include "lod_screen_sizes.h"
#include "material.h"
#include "material_instance.h"
#include "mesh.h"
#include "render_proxy.h"
#include "submesh_lists.h"
#include "batch_collector.h"

#include <entt/entity/handle.hpp>
#include <entt/entity/registry.hpp>
#include <hpp/optional.hpp>

#include <graphics/graphics.h>
#include <math/math.h>
#include <math/matrix_scale.hpp>
#include <reflection/registration.h>
#include <serialization/serialization.h>

#include <array>
#include <chrono>
#include <vector>

namespace unravel
{
class asset_manager;

/**
 * @struct lod_data
 * @brief Contains level of detail (LOD) data for an entity per view.
 * Uses distance-based hysteresis for stable LOD selection combined with time-based dithered transitions.
 */

struct lod_data
{
    std::uint32_t current_lod_index = 0; ///< Current LOD index being rendered.
    std::uint32_t target_lod_index = 0;  ///< Target LOD index to transition to.
    float current_time = 0.0f;           ///< Current time in the LOD transition.
    float transition_time = 0.0f;        ///< Total time for the LOD transition.
    float percent = 0.0f;                ///< Percentage of the model visible (0.0 to 100.0).
    irect32_t rect;                      ///< Screen rectangle of the model.
    math::vec3 center;                   ///< Center of the model in world space.
    
    void calculate_screen_rect(const camera& cam);
};

/**
 * @struct per_camera_lod_state
 * @brief Tracks LOD state and last access frame for a specific view (camera).
 */
struct per_camera_lod_state
{
    lod_data data;                       ///< LOD state for this camera.
    std::uint64_t last_access_frame = 0; ///< Last frame this view accessed this state.
    /// Last frame the model was in this view (model_component::update_view_lod); none before the first.
    hpp::optional<std::uint64_t> last_drawn_frame;
};

/**
 * @struct lod_switches
 * @brief Where a model's levels of detail take over, copied out of it: picking one opens neither the model nor its mesh.
 */
struct lod_switches
{
    /// The most levels it holds.
    static constexpr uint32_t MAX_LEVELS = MAX_KEPT_LOD_SIZES;

    /// The squared screen radius (compute_bounds_screen_radius_squared) at which each level past the first takes over.
    std::array<float, MAX_LEVELS - 1> radii_squared{};
    /// The model's own bias (model::get_lod_selection_bias).
    float bias{0.0f};
    /// The model's levels, or 0 when only the model can pick one (model::compute_lod_index): it overrides its level, or
    /// has more of them than this holds.
    uint8_t level_count{0};

    /// The coarsest level whose size still holds @p screen_radius_squared, whatever the bias.
    auto select(float screen_radius_squared) const -> uint32_t;
    /// The level a model of @p screen_radius_squared draws, as model::compute_lod_index picks it. Not for a level_count
    /// of 0.
    auto pick(float screen_radius_squared, float extra_bias) const -> uint32_t;
};

struct submesh_pose_mat4
{
    /**
     * @brief Shared pool of unique transforms.
     * Multiple submeshes can reference the same transform by index.
     */
    std::vector<math::mat4> transforms;
    
    /**
     * @brief Maps submesh index to a list of transform indices.
     * Key: submesh_index, Value: list of indices into the transforms array
     */
    struct transform_index
    {
        uint32_t index{};
        bool active{};
        bool casts_shadow{true};
        /// The transform mirrors the submesh (math::is_mirrored). Found when the pose is written, so that a draw reads
        /// no matrix for it.
        bool mirrored{};
    };
    /// The model's own world transform mirrors: what the submeshes no transform is mapped to are drawn with. Whoever
    /// writes the pose sets it.
    bool is_owner_mirrored{};

    submesh_lists<transform_index> submesh_to_transform_indices;
    
    /**
     * @brief Clears all data.
     */
    void clear()
    {
        transforms.clear();
        submesh_to_transform_indices.clear();
        is_owner_mirrored = false;
    }

    /**
     * @brief Calls @p visit with each world transform submesh @p submesh_index is drawn at: each active transform mapped
     *        to it, else @p world, the model's own, when none is mapped.
     */
    template<typename Visit>
    void for_each_placement(uint32_t submesh_index, const math::mat4& world, Visit&& visit) const
    {
        if(submesh_index >= submesh_to_transform_indices.size() || submesh_to_transform_indices[submesh_index].empty())
        {
            visit(world);
            return;
        }
        for(const auto& mapped : submesh_to_transform_indices[submesh_index])
        {
            if(mapped.active && mapped.index < transforms.size())
            {
                visit(transforms[mapped.index]);
            }
        }
    }
    
    /**
     * @brief Reserves space for submeshes.
     * @param count Number of submeshes to reserve space for.
     */
    void reserve(size_t count)
    {
        submesh_to_transform_indices.resize(count);
    }

    /**
     * @brief Adds a transform and maps multiple submesh indices to it.
     * All submesh indices in the vector will reference the same transform.
     * @param submesh_indices Submesh indices that should use this transform.
     * @param transform The transform to add.
     * @return The index of the transform in the transforms array.
     */
    template<typename SubmeshIndices>
    auto add_transform(const SubmeshIndices& submesh_indices, const math::mat4& transform, bool active) -> uint32_t
    {
        // Add the transform to the pool
        uint32_t trans_index = add_transform(transform);
        const bool mirrored = math::is_mirrored(transform);

        // Map all submesh indices to this transform
        for(uint32_t submesh_index : submesh_indices)
        {
            map_submesh(submesh_index, trans_index, active, true, mirrored);
        }
        
        return trans_index;
    }

    /**
     * @brief Adds a transform to the shared pool without mapping any submesh to it.
     * @param transform The transform to add.
     * @return The index of the transform in the transforms array.
     */
    auto add_transform(const math::mat4& transform) -> uint32_t
    {
        uint32_t trans_index = static_cast<uint32_t>(transforms.size());
        transforms.emplace_back(transform);
        return trans_index;
    }

    /**
     * @brief Maps a single submesh index to a pooled transform with per-instance flags.
     * @param submesh_index The submesh index to map.
     * @param trans_index Index of the transform in the pool (see add_transform).
     * @param active Whether this instance is rendered at all.
     * @param casts_shadow Whether this instance is rendered into shadow passes.
     */
    void map_submesh(uint32_t submesh_index, uint32_t trans_index, bool active, bool casts_shadow, bool mirrored)
    {
        if(submesh_index >= submesh_to_transform_indices.size())
        {
            submesh_to_transform_indices.resize(submesh_index + 1);
        }
        submesh_to_transform_indices[submesh_index].emplace_back(transform_index{trans_index, active, casts_shadow, mirrored});
    }
    
    /**
     * @brief Gets the number of transform instances for a specific submesh.
     * @param submesh_index The index of the submesh.
     * @return The number of transforms for this submesh.
     */
    auto get_transform_count(uint32_t submesh_index) const -> size_t
    {
        if(submesh_index < submesh_to_transform_indices.size())
        {
            return submesh_to_transform_indices[submesh_index].size();
        }
        return 0;
    }
    
    /**
     * @brief Gets a specific transform for a submesh by its instance index.
     * @param submesh_index The index of the submesh.
     * @param instance_index The instance index (0 to get_transform_count()-1).
     * @return Pointer to the transform, or nullptr if invalid.
     */
    auto get_transform(uint32_t submesh_index, size_t instance_index) const -> const math::mat4*
    {
        const auto* placed = find_active_instance(submesh_index, instance_index);
        return placed != nullptr ? &transforms[placed->index] : nullptr;
    }

    /**
     * @brief Finds an instance of a submesh that draws: its transform and flags in one lookup.
     * @param submesh_index The index of the submesh.
     * @param instance_index The instance index (0 to get_transform_count()-1).
     * @return The instance, whose index is one of transforms, or nullptr if invalid or not active.
     */
    auto find_active_instance(uint32_t submesh_index, size_t instance_index) const -> const transform_index*
    {
        if(submesh_index >= submesh_to_transform_indices.size())
        {
            return nullptr;
        }
        const auto& instances = submesh_to_transform_indices[submesh_index];
        if(instance_index >= instances.size())
        {
            return nullptr;
        }
        const auto& placed = instances[instance_index];
        return placed.active && placed.index < transforms.size() ? &placed : nullptr;
    }
    
    /// Where @p placed (find_active_instance) was last frame, when the pose had @p previous for its transforms: where it
    /// is when those are of another pose.
    auto get_previous_transform(const std::vector<math::mat4>& previous, const transform_index& placed) const
        -> const math::mat4&
    {
        return previous.size() == transforms.size() ? previous[placed.index] : transforms[placed.index];
    }

    /**
     * @brief Checks if a submesh has any transforms.
     * @param submesh_index The index of the submesh.
     * @return True if the submesh has transforms, false otherwise.
     */
    auto has_transforms(uint32_t submesh_index) const -> bool
    {
        return submesh_index < submesh_to_transform_indices.size() && 
               !submesh_to_transform_indices[submesh_index].empty();
    }
};

struct pose_mat4
{
    /**
     * @brief Vector of bone transforms.
     */
    std::vector<math::mat4> transforms;
    /// A skinning palette's matrices mirror what they skin (is_palette_mirrored). Whoever writes the palette sets it.
    bool is_mirrored{};
};

/// Whether the skinning matrices of @p palette mirror what they skin (math::is_mirrored). Bones of one palette agree, so
/// its first one that does not collapse its vertices (a hidden piece's is all zero) says it.
auto is_palette_mirrored(hpp::span<const math::mat4> palette) -> bool;

/**
 * @brief Where a model's skinning palettes changed from one stamp (model_component::get_skinning_pose_stamp) to the
 * next: the palettes of to_stamp are those of from_stamp but at these bones. Only palettes whose bones a system places
 * (a pose override) give one.
 */
struct skinning_palette_changes
{
    uint64_t from_stamp{0};
    uint64_t to_stamp{0};
    /// Per palette, the positions of its bones that changed, ascending.
    std::vector<std::vector<uint32_t>> bones;
};

struct pose_transform
{
    /**
     * @brief Vector of bone transforms.
     */
    std::vector<math::transform> transforms;
};

/**
 * @brief The radius of a sphere on screen, as a fraction of the view height, squared. Under a perspective projection it
 * shrinks with the distance from @p view_origin; under an orthographic one the distance does not matter.
 */
auto compute_bounds_screen_radius_squared(const math::vec3& origin,
                                          float radius,
                                          const math::vec3& view_origin,
                                          const math::mat4& projection) -> float;

/// The same for the sphere around @p world_bounds in @p view, which a model's LOD Screen Sizes and Cull Screen Size are
/// compared with; those are diameters.
auto compute_bounds_screen_radius_squared(const math::bbox& world_bounds, const camera& view) -> float;

/// The submeshes a pass draws, by where their material draws.
enum class model_material_pass : uint8_t
{
    all,
    /// The G-buffer's: every material but those of the translucency pass (graph_material::is_forward).
    deferred,
    /// The translucency pass's alone.
    forward,
};

/// Whether a submesh of @p mat draws in a pass of @p pass.
auto is_material_drawn_in(const material& mat, model_material_pass pass) -> bool;

/**
 * @struct model_submit_extras
 * @brief Optional retained render data consumed by the model submit paths.
 *
 * All members are optional.
 */
struct model_submit_extras
{
    /// Cached world-space per-submesh bounds (owned by model_component and refreshed with the
    /// pose data). When available, per-submesh frustum culling and per-submesh LOD selection
    /// use cheap AABB tests against these bounds - including skinned submeshes, whose bounds
    /// track the animated pose. Submeshes without cached bounds are conservatively drawn.
    const submesh_render_proxies* proxies{nullptr};

    /// True when submitting into a shadow pass. Instances flagged as not casting shadows
    /// (see submesh_pose_mat4::transform_index::casts_shadow) are skipped.
    bool shadow_pass{false};

    /// The model's entity: its skinned submeshes draw with the palette rows the frame gave it
    /// (skinning_palette_buffer::acquire), shared by every view. Without one they get rows of their own.
    entt::const_handle owner{};
    /// The stamps of the model's palettes and of its previous-frame palettes (model_component::
    /// get_skinning_pose_stamp): palettes at rest keep their rows across frames.
    uint64_t skinning_pose_stamp{0};
    uint64_t prev_skinning_pose_stamp{0};
    /// Where the palettes changed since the stamp before (model_component::get_skinning_changes), or null.
    const skinning_palette_changes* skinning_changes{nullptr};

    /// Velocity pass only: previous-frame transforms mirrored from the current ones. When set,
    /// the submit path uploads the matching previous transform via gfx::set_prev_world_transform
    /// (uniform u_prev_world) next to every u_world upload, and skinned submeshes draw with their
    /// previous palettes too. A missing or size-mismatched prev lookup (armature rebuilt, palette
    /// resized) falls back to the CURRENT transform, which degrades that draw to zero object
    /// velocity instead of producing a bogus one. Null pointers (every non-velocity pass) skip the
    /// extra uploads entirely.
    const math::mat4* prev_world_transform{nullptr};
    const std::vector<math::mat4>* prev_submesh_transforms{nullptr};
    const std::vector<pose_mat4>* prev_skinning_transforms{nullptr};

    /// The model's morph deform streams (model_component::get_morph_deform_binding): draws of the mesh they deform
    /// read its morphed vertices. With morph_previous_positions, last frame's as well (the velocity pass's morph
    /// programs read them).
    const morph_deform_binding* morph_deform{nullptr};
    bool morph_previous_positions{false};

    /// Which submeshes the pass draws by where their material draws (is_material_drawn_in): every one, the G-buffer's
    /// (every surface but those of the translucency pass), or the translucency pass's alone.
    model_material_pass material_pass{model_material_pass::all};
};
/// Every shadow view is a candidate (compute_shadow_view_mask).
constexpr uint8_t ALL_SHADOW_VIEWS = 0xFF;

/**
 * @brief Whether a caster's shadow can land anywhere the view can see.
 *
 * A directional light's rays are parallel, so the volume a caster's shadow can ever occupy is
 * its bounds swept along the light direction. If that volume misses the view frustum, nothing
 * the caster shadows is on screen and it can be dropped from every cascade.
 *
 * The cascades cannot make this call themselves: their light-space depth range spans the whole
 * shadow distance in BOTH directions (shadow.cpp builds the base ortho as -far .. +far) so that
 * a caster between the sun and a receiver is still in the map. That depth range accepts
 * everything within the shadow distance along the light axis, which is why a scene looked away
 * from still rasterises all of its geometry without this gate.
 *
 * A point or spot light has no such test, its rays diverge, so there is no single sweep direction.
 * Every ray from it to what it lights stays inside the sphere of its reach instead: a caster wholly
 * outside has nothing to shadow.
 *
 * Default-constructed (no frustum, no sphere) it accepts everything.
 */
struct shadow_reach
{
    /// The sphere around what a point or spot light lights; null accepts every caster.
    const math::bsphere* light_bounds{nullptr};
    /// The view to cull against; null accepts every caster.
    const math::frustum* view_frustum{nullptr};
    /// Unit direction the light TRAVELS (test_swept_aabb needs it normalized).
    math::vec3 light_direction{};
    /// How far along the light a shadow is still within the shadow range.
    float max_distance{};

    /// Whether the shadow of a caster with the bounds @p world_bounds can fall on something in the view.
    auto can_reach_view(const math::bbox& world_bounds) const -> bool;

    /// Whether no caster inside @p world_bounds is turned down.
    auto holds(const math::bbox& world_bounds) const -> bool;
};

/**
 * @brief Picks the shadow views a caster's bounds have to be drawn into, one bit per view
 * (spot: 1 view, point: the 4 tetrahedron faces, directional: the cascades, nearest first).
 *
 * A view gets its bit when the bounds are not outside its light frustum. With
 * @p nesting_frustums the walk STOPS after the first view whose nesting frustum fully contains
 * the bounds: no farther cascade samples that caster, because the lighting shader reads the
 * smallest cascade whose crop holds the receiver inside its edge band (fs_pbr_lighting.sh,
 * CalculateShadowTerms). This is the single owner of that rule - the model level and the
 * submesh level of the shadow submit both go through here.
 *
 * @param frustums The light frustums, @p view_count of them, nearest cascade first.
 * @param world_bounds World AABB of the caster (a whole model, or one submesh instance).
 * @param nesting_frustums For a directional light, each cascade's crop less the lighting's
 *                         edge band, nearest first (see above); null for point / spot lights,
 *                         whose views face different directions.
 * @param reach Rejects the caster outright when the light does not reach it, or its shadow
 *              cannot reach the view. Applied first, because it can clear the whole mask.
 * @param candidate_mask Views to consider at all; the others stay cleared. For a submesh pass
 *                       the mask of its model: bounds inside the model's cannot reach a view
 *                       the model is outside of, nor a cascade behind the one that contains
 *                       the whole model.
 * @return Bit ii set = draw the caster into view ii. Zero = it reaches no view.
 */
auto compute_shadow_view_mask(const math::frustum* frustums,
                              uint8_t view_count,
                              const math::bbox& world_bounds,
                              const math::frustum* nesting_frustums,
                              const shadow_reach& reach = {},
                              uint8_t candidate_mask = ALL_SHADOW_VIEWS) -> uint8_t;

/**
 * @brief Whether compute_shadow_view_mask gives every box inside @p world_bounds the mask @p view_mask it gave those: they
 *        are in one view and whole in it, and whole in what @p reach asks for. The submeshes of
 *        such a caster need no test of their own.
 */
auto holds_shadow_view_mask(const math::frustum* frustums,
                            uint8_t view_mask,
                            const math::bbox& world_bounds,
                            const shadow_reach& reach) -> bool;

/**
 * @class model
 * @brief Structure describing a LOD group (set of meshes), LOD transitions, and their materials.
 */
class model : public crtp_meta_type<model>
{
public:
    SERIALIZABLE(model)

    using seconds_t = std::chrono::duration<float>;

    /**
     * @brief Checks if the model is valid.
     * @return True if the model is valid, false otherwise.
     */
    auto is_valid() const -> bool;

    /**
     * @brief Gets the LOD (Level of Detail) mesh for the specified level.
     * @param lod The level of detail.
     * @return The asset handle for the mesh at the specified LOD (an empty handle without one). A
     * reference into the model: callers on per-frame paths read it in place instead of counting a
     * reference on the link every model of that mesh shares.
     */
    auto get_lod(uint32_t lod) const -> const asset_handle<mesh>&;

    /// What a model LOD draws: a mesh, and a level inside it.
    struct resolved_lod
    {
        /// As get_lod returns it: an empty handle without one, and a reference into the model.
        const asset_handle<mesh>& mesh_asset;
        /// One slot: the mesh's own LODs are the model's, so this is the model LOD. Several slots: each LOD is a whole mesh
        /// of its own, drawn at its level 0.
        uint32_t mesh_lod;
    };

    /**
     * @brief Resolves model LOD @p model_lod to the mesh and the level inside it that it draws.
     */
    auto resolve_lod(uint32_t model_lod) const -> resolved_lod;

    /**
     * @brief Sets the LOD (Level of Detail) mesh for the specified level.
     * @param mesh The mesh to set.
     * @param lod The level of detail.
     */
    void set_lod(asset_handle<mesh> mesh, uint32_t lod);

    /**
     * @brief Sets the shared material of a slot. The slot's material instance keeps its overrides, which now
     * apply on top of this material.
     * @param material The shared material asset.
     * @param index The slot.
     */
    void set_shared_material(asset_handle<material> material, uint32_t index);

    /**
     * @brief Gets all the LOD meshes.
     * @return A constant reference to the vector of LOD meshes.
     */
    auto get_lods() const -> const std::vector<asset_handle<mesh>>&;

    /**
     * @brief Gets the number of LOD levels available.
     * If there is only one explicit mesh, returns the internal LOD count of that mesh.
     * Otherwise, returns the number of mesh LODs.
     * @return Number of LOD levels available.
     */
    auto get_lods_count() const -> uint32_t;

    /**
     * @brief Sets the LOD meshes.
     * @param lods The vector of LOD meshes to set.
     */
    void set_lods(const std::vector<asset_handle<mesh>>& lods);

    /**
     * @brief Gets the shared material of every slot.
     */
    auto get_shared_materials() const -> const std::vector<asset_handle<material>>&;

    /**
     * @brief Gets the material instance of every slot (at least one per shared material).
     */
    auto get_material_instances() const -> const std::vector<material_instance>&;

    /**
     * @brief Sets the shared material of every slot; the material instances keep their overrides.
     */
    void set_shared_materials(const std::vector<asset_handle<material>>& materials);

    /**
     * @brief Sets the material instance of every slot.
     */
    void set_material_instances(const std::vector<material_instance>& instances);

    /**
     * @brief Fills the slots that have no material of their own - empty, or still holding the
     * default_material() set_lod fills new slots with - with LOD 0's default (imported) materials.
     * Waits for no material: one that is not compiled yet goes in as its handle, which its compile
     * fills, and the slot draws nothing until then.
     * @param am Resolves the material assets.
     * @param wait Waits for LOD 0 to finish loading when true; otherwise only a loaded LOD 0 counts.
     * @return False when LOD 0 is not loaded (still loading, or not compiled yet): nothing changed.
     */
    auto apply_default_materials(asset_manager& am, bool wait) -> bool;

    /**
     * @brief Marks the model to take LOD 0's default materials once that mesh loads: a model made
     * from a mesh that was still loading has none yet. Not saved.
     */
    void set_default_materials_pending(bool pending);
    auto is_default_materials_pending() const -> bool;

    /**
     * @brief Gets the shared material of a slot.
     * @return An empty handle when the slot does not exist; a reference into the model, like get_lod().
     */
    auto get_shared_material(uint32_t index) const -> const asset_handle<material>&;

    /**
     * @brief Gets the material instance of a slot: this model's overrides of the slot's shared material.
     * @return An instance without overrides when the slot does not exist.
     */
    auto get_material_instance(uint32_t index) const -> const material_instance&;

    /**
     * @brief Gets the material instance of a slot for editing; creates the slot's instance when needed.
     */
    auto get_material_instance(uint32_t index) -> material_instance&;

    /**
     * @brief The material a slot draws with: its material instance resolved over the shared material, or the
     * shared material when the instance has no overrides (or was not resolved yet, see update_material_instances).
     */
    auto get_render_material(uint32_t index) const -> material::sptr;

    /// The material a slot draws with, as get_render_material, but null while its shared material is still loading:
    /// never waits, for what runs every frame.
    auto find_loaded_render_material(uint32_t index) const -> material::sptr;

    /// Calls @p visit with each loaded material the slots draw with (find_loaded_render_material); never waits. Every
    /// model asks each frame, from every pool thread, so a shared material is read in place: @p visit neither keeps it
    /// nor waits for an asset (asset_handle::visit).
    template<typename Visitor>
    void for_each_loaded_render_material(Visitor&& visit) const
    {
        for(uint32_t i = 0; i < uint32_t(materials_.size()); ++i)
        {
            if(const auto* own = find_own_material(i))
            {
                visit(*own);
            }
            else if(materials_[i].is_valid())
            {
                materials_[i].visit(
                    [&visit](const material* shared)
                    {
                        if(shared != nullptr)
                        {
                            visit(*shared);
                        }
                    });
            }
        }
    }

    /// The materials the batches of a slot are made of (find_batch_materials); null in a slot without one.
    struct batch_materials
    {
        /// What the G-buffer batches the slot by: the material it draws with, or its shared one when the overrides of its
        /// material instance only change values an instance of the batch carries itself.
        const material* drawn{};
        /// The slot's own material whose per-instance values its instances carry; null when they carry none.
        const material* material_override{};
        /// What the slot's shadow is cast with: the shared material while the overrides feed nothing a shadow reads
        /// (material_instance::get_resolved_shares_shadow), so its casters batch with that material's others.
        const material* shadow{};
        /// The shared material is still on its way: the others are null.
        bool is_loading{false};
    };

    /// The batch_materials of slot @p index, read in place: no wait and no reference counted. Call under an
    /// epoch_domain::guard, which they are valid for, in a task that asked for the materials before
    /// (asset_handle::look).
    auto find_batch_materials(uint32_t index) const -> batch_materials;

    /// A reference to @p mat, one of the batch_materials of slot @p index, for a batch to hold. The slot's shared material
    /// when it was reloaded since. Waits for that to load.
    auto get_batch_reference(uint32_t index, const material* mat) const -> material::sptr;

    /**
     * @brief Brings the resolved materials of the material instances up to date. Not thread safe for one model:
     * the model system calls it once a frame from that model's task.
     */
    void update_material_instances();

    /// Takes the resolved materials of @p previous, the model this copy replaces, slot by slot
    /// (material_instance::adopt_resolved).
    void adopt_resolved_materials(model& previous);

    /**
     * @brief Gets whether LOD override is enabled.
     * @return True if LOD override is enabled, false otherwise.
     */
    auto get_lod_override_enabled() const -> bool;

    /**
     * @brief Sets whether LOD override is enabled.
     * @param enabled True to enable LOD override, false to disable.
     */
    void set_lod_override_enabled(bool enabled);

    /**
     * @brief Gets the LOD override level.
     * @return The LOD level to use when override is enabled.
     */
    auto get_lod_override_level() const -> uint32_t;

    /**
     * @brief Sets the LOD override level.
     * @param level The LOD level to use when override is enabled.
     */
    void set_lod_override_level(uint32_t level);

    /// The screen sizes set for this model's levels of detail (see set_lod_screen_sizes); empty for the default ones.
    auto get_lod_screen_sizes() const -> const std::vector<float>&;

    /**
     * @brief Sets the screen size at which each level of detail takes over from the one before, level 0 first.
     * @param sizes Shares of a view's height (as a diameter). Empty takes the default sizes, and so does every level
     *              past the list's end (see get_lod_screen_size).
     */
    void set_lod_screen_sizes(const std::vector<float>& sizes);

    /**
     * @brief Gets the LOD selection bias.
     * @return The bias value added to the calculated LOD index.
     */
    auto get_lod_selection_bias() const -> float;

    /**
     * @brief Sets the LOD selection bias.
     * @param bias The bias value to add to the calculated LOD index.
     *              Positive values select less detailed LODs, negative values select more detailed LODs.
     */
    void set_lod_selection_bias(float bias);

    /**
     * @brief Gets the LOD transition time in seconds.
     * @return The transition duration (0 = instant switch, >0 = smooth dithered crossfade).
     */
    auto get_lod_transition_time() const -> seconds_t;

    /**
     * @brief Sets the LOD transition time in seconds.
     * @param time The transition duration (0 = instant switch, >0 = smooth dithered crossfade).
     */
    void set_lod_transition_time(seconds_t time);

    /// The share of a view's height a model's bounds cover, as a diameter, below which it is not drawn, by default.
    static constexpr float DEFAULT_CULL_SCREEN_SIZE = 0.005f;

    /**
     * @brief Gets the cull screen size: the share of a view's height (as a diameter) the model's bounds must cover to
     * be drawn and to cast a shadow in it, 0 to 1. 0 never hides it for its size.
     */
    auto get_cull_screen_size() const -> float;

    /**
     * @brief Sets the cull screen size (see get_cull_screen_size); kept between 0 and 1.
     */
    void set_cull_screen_size(float size);

    /**
     * @brief The squared screen radius (compute_bounds_screen_radius_squared) of bounds that cover the cull screen size:
     * a model with a smaller one is not drawn in that view and casts no shadow into it.
     */
    auto get_cull_radius_squared() const -> float;

    /**
     * @brief Calculates the LOD data for the model using distance-based hysteresis with time-based transitions.
     * Hysteresis prevents rapid LOD switching; transitions smooth the actual switch when it occurs.
     * Uses data.current_lod_index for hysteresis and updates target_lod_index when a switch is triggered.
     *
     * Screen size is measured from the pose-aware world bounds (the same box culling uses -
     * see model_component::get_world_bounds), so animated/root-motion models select LOD from
     * where their geometry actually is, not from the bind-pose box at the entity transform.
     *
     * @param data The LOD data to calculate and update.
     * @param world_bounds Pose-aware world-space bounds of the model.
     * @param cam The camera.
     * @param dt Delta time for updating transition progress.
     * @param fades Whether a switch fades from the level the view last drew; otherwise it is made at once.
     * @return True if the LOD data was calculated successfully, false when the model is not
     *         loaded, has unpopulated bounds, or is below its cull screen size (culled).
     */
    auto calculate_lod_data(lod_data& data,
                            const math::bbox& world_bounds,
                            const camera& cam,
                            float dt,
                            bool fades = true) const -> bool;

    /**
     * @brief Computes a LOD index for this model without hysteresis, transitions or
     * visibility culling.
     *
     * Used by passes that need a distance-appropriate LOD but do not track per-camera
     * LOD state (e.g. shadow rendering).
     *
     * @param world_bounds Pose-aware world-space bounds of the model (see
     *                     model_component::get_world_bounds).
     * @param cam Camera whose position drives the screen-size computation.
     * @param extra_bias Additional LOD bias on top of the model's own selection bias
     *                   (positive = coarser).
     * @return The selected LOD index (0 when no LOD table is available).
     */
    auto compute_lod_index(const math::bbox& world_bounds, const camera& cam, float extra_bias = 0.0f) const
        -> uint32_t;

    /// Where the levels take over, for what picks one without the model (compute_lod_index). Waits for a mesh that is
    /// still loading, as the count of its levels does.
    auto get_lod_switches() const -> lod_switches;

    /// What the model's mesh knows of its levels (mesh::get_lod_unseen_sizes), waited for while it loads. Nothing is
    /// known of a mesh per level, nor where a material moves the vertices.
    auto get_lod_unseen_sizes() const -> lod_unseen_sizes;

    /// Where the levels of @p shape, the mesh the model draws, take over for one of its submeshes, which is drawn at a
    /// coarser level than the model when it alone is that small (model_part_view). None for a model that overrides its
    /// level, whose levels are meshes of their own, or whose mesh has other submeshes at each.
    auto get_part_lod_switches(const mesh& shape) const -> lod_switches;

    /**
     * @struct submit_callbacks
     * @brief Callbacks for submitting the model for rendering.
     */
    struct submit_callbacks
    {
        /**
         * @struct params
         * @brief Parameters for the submit callbacks.
         */
        struct params
        {
            /// Indicates if the model is skinned.
            bool skinned{};
            bool preserve_state{};
            /// The submesh's world matrix mirrors it: its draw culls the other faces (get_drawn_cull).
            bool mirrored{};
        };

        /// Callback for setup begin.
        std::function<void(const params& info)> setup_begin;
        /// Callback for setting up per instance.
        std::function<void(const params& info)> setup_params_per_instance;
        /// Callback for setting up per submesh.
        std::function<void(const params& info, const material&)> setup_params_per_submesh;
        /// Callback for setup end.
        std::function<void(const params& info)> setup_end;
    };

    /**
     * @brief Submits the model for rendering.
     * @param world_transform The world transform of the model.
     * @param submesh_transforms The submesh transforms (many-to-many mapping).
     * @param skinning_transforms The skinning matrices per submesh.
     * @param model_lod The model LOD to render (resolve_lod).
     * @param callbacks The submit callbacks.
     * @param frustum Optional view frustum: the submeshes outside it are left out (model_part_view).
     * @param view Optional camera, in which a submesh that is small by itself is drawn at a coarser LOD than
     *             @p model_lod (model_part_view).
     */
    void submit(const math::mat4& world_transform,
                const submesh_pose_mat4& submesh_transforms,
                const std::vector<pose_mat4>& skinning_transforms,
                unsigned int model_lod,
                const submit_callbacks& callbacks,
                const math::frustum* frustum = nullptr,
                const camera* view = nullptr,
                const model_submit_extras& extras = {}) const;

    /**
     * @struct submit_vertex_pulling_callbacks
     * @brief Callbacks for submitting the model using vertex-pulling rendering.
     *
     * Vertex-pulling rendering procedurally generates vertices in the vertex shader
     * from @c gl_VertexID and reads per-vertex data (positions, bone indices, bone
     * weights, ...) directly from the vertex buffer bound as a read-only compute
     * buffer. Before each per-submesh callback the model has already:
     *   - Set @c u_world via @c gfx::set_world_transform() with the per-submesh
     *     non-skinned matrix, or bound the submesh's bone palette
     *     (skinning_palette_buffer::bind).
     *   - Bound the mesh's hardware vertex buffer on compute stage @c 0, its
     *     hardware index buffer on compute stage @c 1 and the buffer the positions
     *     come from on compute stage @c 2 (all read-only): the mesh's vertex buffer,
     *     or a morphed mesh's deform stream (model_submit_extras::morph_deform).
     * The callback is expected to set the shader program, any additional uniforms,
     * render state, call @c bgfx::setVertexCount(...) with the effect-specific
     * vertex multiplier, and finally @c bgfx::submit(...) on the desired view.
     */
    struct submit_vertex_pulling_callbacks
    {
        /**
         * @struct params
         * @brief Per-invocation information for a vertex-pulling submesh submit.
         *
         * Attribute offsets and vertex stride are expressed in @c sizeof(float)
         * elements because the vertex buffer is exposed to shaders as a
         * @c Buffer<float>. Bone indices/weights offsets are only meaningful when
         * @c skinned is @c true; the caller should ignore them otherwise.
         */
        struct params
        {
            bool skinned{};                    ///< True during the skinned pass, false during non-skinned.
            bool preserve_state{};             ///< Hint: mirror @c submit_callbacks::params::preserve_state.
            bool mirrored{};                   ///< As @c submit_callbacks::params::mirrored.
            uint32_t submesh_index{};          ///< Submesh index within the LOD mesh.
            uint32_t index_start{};            ///< Starting index of the submesh in the index buffer (in indices).
            uint32_t index_count{};            ///< Number of indices making up the submesh.
            uint32_t vertex_stride_floats{};   ///< Vertex stride of the mesh's vertex buffer (stage 0), in floats.
            uint32_t position_stride_floats{}; ///< Vertex stride of the positions buffer (stage 2), in floats.
            uint32_t position_offset_floats{}; ///< Offset of the position in the positions buffer (stage 2), in floats.
            uint32_t weight_offset_floats{};   ///< Byte offset of the bone weight attribute converted to floats.
            uint32_t indices_offset_floats{};  ///< Byte offset of the bone indices attribute converted to floats.
        };

        /// Called once per pass (once for non-skinned, once for skinned). Typically used to bind the program.
        std::function<void(const params& info)> setup_begin;
        /// Called once per pass after @c setup_begin. Typically used to set instance-level uniforms.
        std::function<void(const params& info)> setup_params_per_instance;
        /// Called once per submesh instance after u_world (a skinned submesh: its bone palette) and the raw
        /// VB/IB have been bound.
        std::function<void(const params& info)> setup_params_per_submesh;
        /// Called once per pass at the end. Typically used to end the program.
        std::function<void(const params& info)> setup_end;
    };

    /**
     * @brief Submits the model using vertex-pulling rendering.
     *
     * Mirrors @ref submit but skips per-submesh material handling and bind_render_buffers
     * calls, and instead exposes the raw vertex/index buffers as read-only compute
     * buffers so the shader can procedurally generate vertices from @c gl_VertexID. A
     * morphed mesh whose deform stream a shader can read (morph_deform_binding::
     * deforms_readable) gives its deformed positions; otherwise the rest positions.
     *
     * @param world_transform The world transform of the model.
     * @param submesh_transforms The submesh transforms (many-to-many mapping).
     * @param skinning_transforms The per-submesh skinning matrices.
     * @param model_lod The model LOD to render (resolve_lod).
     * @param callbacks The vertex-pulling submit callbacks.
     * @param frustum Optional view frustum for per-submesh culling on large meshes.
     * @param view Optional camera enabling per-submesh LOD selection. Same semantics as
     *             @ref submit.
     */
    void submit_for_vertex_pulling(const math::mat4& world_transform,
                                   const submesh_pose_mat4& submesh_transforms,
                                   const std::vector<pose_mat4>& skinning_transforms,
                                   unsigned int model_lod,
                                   const submit_vertex_pulling_callbacks& callbacks,
                                   const math::frustum* frustum = nullptr,
                                   const camera* view = nullptr,
                                   const model_submit_extras& extras = {}) const;

    /// An empty palette list: submit() draws only a model's non-skinned submeshes with it (the skinned ones are batched).
    static auto get_empty_skinning() -> const std::vector<pose_mat4>&;

    /// Gives the model at least one slot per material of LOD 0's mesh, keeping each slot's material by index; a new slot
    /// takes the default material. Never removes a slot, so a saved list survives a mesh that is unavailable (loading,
    /// failed, not compiled) or that a reimport left with fewer materials. Never waits. Not thread safe for one model, as
    /// update_material_instances.
    void fit_materials_to_mesh();

    /// The change keys of the materials the slots draw with (each slot's resolved material instance when it has
    /// overrides, else its shared material; material::add_change_keys), summed per render_change aspect: an edit or a
    /// texture reload moves only the aspects it changed. A material still loading counts 0. Never waits for a load,
    /// so it can run on pool threads.
    auto get_materials_change_keys() const -> render_change_values;

    /// The render_change aspects this model draws differently from @p previous: geometry when the LOD meshes or
    /// their selection differ, and per slot every material aspect for another shared material, else the aspects of
    /// the overrides that changed (material_instance::get_changes_from).
    auto get_changes_from(const model& previous) const -> render_change::mask;

    /**
     * @brief Gets the default material.
     * @return A reference to the default material asset handle.
     */
    static auto default_material() -> asset_handle<material>&;

    /**
     * @brief Gets the fallback material.
     * @return A reference to the fallback material asset handle.
     */
    static auto fallback_material() -> asset_handle<material>&;

private:
    /// How many levels of detail a model has, and the unseen sizes they draw by (get_lod_unseen_sizes).
    struct model_levels
    {
        uint32_t count{0};
        lod_unseen_sizes unseen_sizes{};
    };
    /// The levels inside @p loaded; none for null.
    auto read_levels(const mesh* loaded) const -> model_levels;
    /// Whether a loaded material the model draws with moves the vertices (graph_material::uses_world_position_offset).
    auto has_vertex_offsets() const -> bool;
    /// The model's levels, waited for while a single mesh loads. Nothing is known of a mesh per level.
    auto get_levels() const -> model_levels;

    /**
     * @brief Resizes the materials based on the mesh.
     * @param mesh The mesh to use for resizing the materials.
     */
    void resize_materials(const asset_handle<mesh>& mesh);

    /// Gives the model @p slot_count slots, a new one taking the default material, with their material instances.
    void resize_material_slots(size_t slot_count);

    /// Gives every shared material a material instance and points each instance at its slot's shared material.
    void sync_material_instances();

    /// The material a slot draws with (get_render_material), waiting for its shared material to load when @p wait.
    auto resolve_render_material(uint32_t index, bool wait) const -> material::sptr;
    /// What slot @p index draws with in place of its shared material: the resolved material of its instance while that
    /// overrides something, else null.
    auto find_own_material(uint32_t index) const -> const material*
    {
        const bool has_own = index < material_instances_.size() && material_instances_[index].has_overrides();
        return has_own ? material_instances_[index].get_resolved().get() : nullptr;
    }

    /// The shared material of every slot.
    std::vector<asset_handle<material>> materials_;

    /// LOD 0's default materials still have to be applied (see set_default_materials_pending).
    bool default_materials_pending_{false};

    /// The material instance of every slot; never shorter than materials_ (see sync_material_instances).
    std::vector<material_instance> material_instances_;

    /// Collection of all LODs for this model.
    std::vector<asset_handle<mesh>> mesh_lods_;

    /// Whether LOD override is enabled.
    bool lod_override_enabled_{false};
    /// LOD level to use when override is enabled.
    uint32_t lod_override_level_{0};
    /// Bias value added to calculated LOD index (positive = less detailed, negative = more detailed).
    float lod_selection_bias_{0.0f};
    /// Hysteresis factor to prevent rapid LOD switching, as a fraction of a LOD's screen size limit.
    float lod_hysteresis_{0.02f};
    /// LOD transition duration in seconds (0 = instant switching, >0 = smooth dithered crossfade).
    seconds_t lod_transition_time_{0.0f};
    /// The share of a view's height the model must cover to be drawn there (get_cull_screen_size).
    float cull_screen_size_{DEFAULT_CULL_SCREEN_SIZE};

    /// The screen sizes set for the levels (get_lod_screen_sizes).
    std::vector<float> lod_screen_sizes_;
};

} // namespace unravel
