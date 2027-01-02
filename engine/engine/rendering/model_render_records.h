#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/layer_component.h>
#include <engine/ecs/ecs.h>
#include <engine/rendering/batch_key.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/model.h>
#include <engine/rendering/model_draw_parts.h>
#include <engine/rendering/skinning_palette_buffer.h>

#include <base/prefetch.hpp>
#include <math/math.h>
#include <spatial/box_index.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{
class model_component;
class transform_component;

/// What culling reads of one model: a copy, so that turning a model down opens neither its component nor its mesh.
struct model_cull_record
{
    /// model_component::get_world_bounds.
    math::bbox world_bounds;
    /// The render frame in which what a shadow reads of the model last changed (render_interest::shadow_caster).
    uint64_t shadow_change_frame{0};
    /// How a model that casts shadows picks its level of detail (model_render_records::pick_lod).
    lod_switches lods;
    /// The squared screen radius below which the model is not drawn (model::get_cull_radius_squared).
    float cull_radius_squared{0.0f};
    /// The layers of the model's entity.
    int layers{0};
    /// The pass that wrote the record: one of an earlier pass holds no model.
    uint32_t pass{0};
    bool is_static{false};
    bool casts_shadow{false};
    /// A material changes the model's shadow every frame (graph_material::is_shadow_animated).
    bool is_shadow_animated{false};
    /// A material may cast the model's shadow from outside its bounds (graph_material::has_unbounded_shadow).
    bool has_unbounded_shadow{false};

    /// Whether the model is too small to be drawn, or to cast a shadow, where its bounds have the squared screen radius
    /// @p screen_radius_squared (compute_bounds_screen_radius_squared). Bounds not measured yet are never too small.
    auto is_too_small(float screen_radius_squared) const -> bool
    {
        return world_bounds.is_populated() && screen_radius_squared < cull_radius_squared;
    }

    /// Whether the model is on one of the layers of @p mask.
    auto is_on(const layer_mask& mask) const -> bool
    {
        return (layers & mask.mask) != 0;
    }

    /// Whether the model casts shadows and is on one of the layers of @p mask.
    auto casts_shadow_on(const layer_mask& mask) const -> bool
    {
        return casts_shadow && is_on(mask);
    }
};

/// What a model's material decides about the batches of the submeshes it draws. The materials are pointers that are only
/// compared with what a batch holds references to (batch_key_view).
struct model_draw_material
{
    /// batch_key::material_ptr. Null when the G-buffer draws nothing with it: the slot is empty, or is_forward.
    const material* drawn{};
    /// batch_instance::material_override.
    const material* material_override{};
    /// shadow_batch_key::masked_graph.
    const material* masked_graph{};
    /// shadow_batch_key::cull of a submesh that is not mirrored.
    cull_type shadow_cull{cull_type::counter_clockwise};
    bool casts_shadow{false};
    /// The G-buffer batches what is mirrored apart (is_mirrored_batch).
    bool splits_mirrored{false};
    /// The translucency pass draws the surface, not the G-buffer (graph_material::is_forward).
    bool is_forward{false};
    /// Its rigid submeshes may be drawn from clusters, whatever level of detail they ask for (model_draw::takes_clusters): draws of
    /// clusters can take the materials of the surface and of its shadow (can_draw_clusters), and nothing but the size on screen
    /// picks the model's level (model::has_lod_settings), among those of one mesh.
    bool takes_clusters{false};
};

/// What a pass needs to know of a model before it draws any of it.
struct model_draw_traits
{
    bool is_skinned{false};
    /// Its weights move its mesh, or it has a deform stream (model_component::needs_morph_deform): the pass that
    /// draws it asks its component which vertices to draw.
    bool may_morph{false};
    /// The translucency pass draws some of it.
    bool has_forward{false};
    /// It holds the matrices of the last frame: the model moved.
    bool is_moving{false};
};

/// One submesh of a model as a view draws it.
struct model_draw
{
    const mesh* shape{};
    const model_draw_material* material{};
    const math::mat4* world{};
    /// Null while the model does not move.
    const math::mat4* prev_world{};
    uint32_t submesh_index{0};
    /// The level of detail inside @ref shape, and that of the model.
    uint32_t lod_index{0};
    uint32_t model_lod{0};
    bool is_skinned{false};
    bool is_mirrored{false};

    /// Whether it may be drawn from clusters.
    auto takes_clusters() const -> bool
    {
        return !is_skinned && material->takes_clusters;
    }

    /// What the G-buffer batches it by.
    auto get_key() const -> batch_key_view
    {
        return {shape, material->drawn, uint16_t(lod_index), is_mirrored && material->splits_mirrored, submesh_index};
    }

    /// What its shadow is batched by.
    auto get_shadow_key() const -> shadow_batch_key_view
    {
        return {shape, lod_index, submesh_index, get_drawn_cull(material->shadow_cull, is_mirrored), material->masked_graph};
    }

    /// The same for draws of clusters: one takes every submesh of the mesh, and the clusters are those of every level of detail.
    auto get_cluster_key() const -> batch_key_view
    {
        auto key = get_key();
        key.lod_index = 0;
        key.submesh_index = 0;
        return key;
    }
    auto get_cluster_shadow_key() const -> shadow_batch_key_view
    {
        auto key = get_shadow_key();
        key.lod_index = 0;
        key.submesh_index = 0;
        return key;
    }
};

/**
 * @brief What drawing reads of one model that is one rigid submesh in one place at every level of detail: enough to batch
 * it without opening its component, its lists, its mesh or its material.
 */
struct alignas(64) model_draw_record
{
    /// The world matrix of the submesh.
    math::mat4 world{1.0f};
    /// The matrix of the last frame, which the component keeps; null while the model does not move.
    const math::mat4* prev_world{};
    const mesh* mesh_ptr{};
    model_draw_material material;
    /// The pass that wrote the record: one of an earlier pass draws no model.
    uint32_t pass{0};
    /// The matrix mirrors the submesh (math::is_mirrored).
    bool is_mirrored{false};
    /// The submesh and its material cast a shadow.
    bool casts_shadow{false};
    /// The submesh's own box is tighter than the model's (model_render_records::draw_bounds_).
    bool has_tighter_bounds{false};

    /// The model at level of detail @p lod_index.
    auto get_draw(uint32_t lod_index) const -> model_draw
    {
        return {mesh_ptr, &material, &world, prev_world, 0, lod_index, lod_index, false, is_mirrored};
    }
};
static_assert(sizeof(model_draw_record) == 128, "All but the matrix fits one cache line, the only one collecting draws reads.");

/// What a model draws at a level of detail: a range of model_draw_parts::parts.
struct model_draw_level
{
    /// Null while it is not loaded, and for a model without a mesh.
    const mesh* shape{};
    /// The level inside @ref shape.
    uint32_t mesh_lod{0};
    uint32_t first_part{0};
    uint32_t part_count{0};
    /// The mesh has several submeshes (model_part_view).
    bool is_split{false};
    /// The mesh is still on its way: drawing the level waits for it (model_render_records::open).
    bool is_loading{false};
};

/// What the parts of a model were made from, besides its meshes: while it is the same, they are.
struct model_parts_source
{
    /// The matrices of the pose, which the parts point at: a copied component has the version of its source, but matrices
    /// of its own.
    const math::mat4* pose{};
    /// The boxes of the pose; null while they are not current (model_component::find_current_proxies).
    const submesh_render_proxies* proxies{};
    /// submesh_render_proxies::version, and the stamp of the palettes.
    uint64_t pose_version{0};
    uint64_t skinning_stamp{0};
    bool is_owner_mirrored{false};
    bool is_moving{false};
    /// The model's own matrix, for the parts it places itself.
    math::mat4 world{1.0f};

    auto operator==(const model_parts_source& other) const -> bool = default;
};

/**
 * @brief What drawing reads of every other model: a model_draw_part for each submesh in each place, and the materials.
 *
 * The parts follow the pose and stay as they are while it does. The materials are read again in every pass.
 */
struct alignas(64) model_draw_parts
{
    /// Those of every level, in the order collect_draw_parts gives.
    std::vector<model_draw_part> parts;
    /// What every level draws while it does not has_levels: the parts are the same at each, of its own level of the mesh.
    model_draw_level common;
    /// The pass that wrote the materials: one of an earlier pass draws no model.
    uint32_t pass{0};
    model_draw_traits traits;
    /// The levels are meshes of their own, or the mesh has other submeshes at each: @ref levels tells them apart.
    bool has_levels{false};
    /// The boxes of the parts are those of the pose: a view leaves out what it does not see.
    bool has_current_bounds{false};
    /// A material is still on its way, as model_draw_level::is_loading.
    bool is_loading{false};

    /// The material of each data group of the meshes. On the second cache line, with all else that drawing reads.
    std::vector<model_draw_material> materials;
    /// Where the levels take over for one part (model::get_part_lod_switches).
    lod_switches lods;

    std::vector<model_draw_level> levels;
    /// The number of materials the parts name.
    uint32_t group_count{0};
    model_parts_source source;

    auto get_level(uint32_t model_lod) const -> model_draw_level
    {
        if(has_levels)
        {
            return levels[std::min<size_t>(model_lod, levels.size() - 1)];
        }
        auto level = common;
        level.mesh_lod = model_lod;
        return level;
    }

    auto get_parts(const model_draw_level& level) const -> hpp::span<const model_draw_part>
    {
        return {parts.data() + level.first_part, level.part_count};
    }

    /// What @p view sees of the parts of @p level.
    auto make_view(const model_draw_level& level, const camera& view) const -> model_part_view
    {
        return {has_current_bounds ? &view.get_frustum() : nullptr, &view, lods, level.mesh_lod, level.is_split};
    }
};

/// How a pass draws a model: in batches with the others, or one by one from its component (model::submit).
struct model_draw_ways
{
    bool batches_rigid{false};
    bool batches_skinned{false};

    /// The way of a pass that batches rigid submeshes (@p is_batching) and skinned ones (@p is_batching_skinned).
    /// @param is_morphed The model draws a deform stream of its own, which no batch binds.
    static auto pick(const model_draw_traits& traits, bool is_morphed, bool is_batching, bool is_batching_skinned)
        -> model_draw_ways
    {
        model_draw_ways ways;
        ways.batches_skinned = traits.is_skinned && is_batching_skinned && !is_morphed;
        ways.batches_rigid = is_batching && !is_morphed && (ways.batches_skinned || !traits.is_skinned);
        return ways;
    }

    auto batches(const model_draw& draw) const -> bool
    {
        return draw.is_skinned ? batches_skinned : batches_rigid;
    }
    /// The batches take some of its submeshes.
    auto draws_batched() const -> bool
    {
        return batches_rigid || batches_skinned;
    }
    /// Some of its submeshes are left to model::submit: the rigid ones, and the skinned ones unless they are batched. A
    /// model may draw both ways, its skinned submeshes in batches and its rigid ones alone.
    auto draws_alone() const -> bool
    {
        return !batches_rigid;
    }
    /// The palettes of the skinned submeshes left to model::submit; empty when there are none.
    auto get_lone_skinning(const model_component& model_comp) const -> const std::vector<pose_mat4>&;
};

class model_render_records;

/// The submeshes of a model with something to draw: those a view sees, and the others.
struct submesh_counts
{
    uint32_t visible{0};
    uint32_t culled{0};
};

/**
 * @brief One model as a pass draws it: what its records hold of it, looked up once (model_render_records::open). Valid
 * until the records are written again.
 */
class drawn_model
{
public:
    /// The slot of its record (model_render_records).
    auto get_slot() const -> uint32_t
    {
        return slot_;
    }

    /// What the model is.
    auto get_traits() const -> model_draw_traits
    {
        if(sole_ != nullptr)
        {
            return {false, false, sole_->material.is_forward, sole_->prev_world != nullptr};
        }
        return parts_ != nullptr ? parts_->traits : model_draw_traits{};
    }

    /// Whether it may draw several submeshes, each with a box of its own.
    auto has_parts() const -> bool
    {
        return parts_ != nullptr;
    }

    /// The handle of the mesh @p draw, one of its own, draws.
    auto get_mesh(const model_draw& draw) const -> const asset_handle<mesh>&;

    /// How a pass that batches rigid submeshes (@p is_batching) and skinned ones (@p is_batching_skinned) draws it.
    auto pick_ways(bool is_batching, bool is_batching_skinned) const -> model_draw_ways
    {
        const auto traits = get_traits();
        return model_draw_ways::pick(traits, traits.may_morph && is_morphed(), is_batching, is_batching_skinned);
    }

    /// The rows of its skinning palettes, which every view of the frame shares (skinning_palette_buffer::acquire). With
    /// those of the last frame @p with_previous, when the model moves.
    auto acquire_palette_rows(bool with_previous) const -> skinning_palette_buffer::model_rows;

    /// Calls @p visit with each model_draw the G-buffer of @p view draws of it at level of detail @p model_lod.
    template<typename Visitor>
    void for_each_drawn(uint32_t model_lod, const camera& view, Visitor&& visit) const
    {
        if(sole_ != nullptr)
        {
            if(sole_->material.drawn != nullptr)
            {
                visit(sole_->get_draw(model_lod));
            }
            return;
        }
        if(parts_ == nullptr)
        {
            return;
        }
        const auto level = parts_->get_level(model_lod);
        const auto seen = parts_->make_view(level, view);
        for(const auto& part : parts_->get_parts(level))
        {
            const auto& material = parts_->materials[part.data_group];
            if(material.drawn != nullptr && seen.sees(part.bounds))
            {
                visit(make_draw(level, material, part, seen.pick_lod(part.bounds), model_lod));
            }
        }
    }

    /// Calls @p visit with each model_draw it casts a shadow with at level of detail @p model_lod, and with the views that
    /// casts into, a bit each: @p view_mask, those the model casts into, or fewer.
    /// @param get_mask The views a world box casts into.
    template<typename GetMask, typename Visitor>
    void for_each_cast(uint32_t model_lod, uint8_t view_mask, const GetMask& get_mask, Visitor&& visit) const
    {
        if(sole_ != nullptr)
        {
            if(sole_->casts_shadow)
            {
                visit(sole_->get_draw(model_lod), sole_->has_tighter_bounds ? get_mask(get_sole_bounds()) : view_mask);
            }
            return;
        }
        if(parts_ == nullptr)
        {
            return;
        }
        const auto level = parts_->get_level(model_lod);
        for(const auto& part : parts_->get_parts(level))
        {
            const auto& material = parts_->materials[part.data_group];
            if(!part.casts_shadow || !material.casts_shadow)
            {
                continue;
            }
            const bool has_bounds = parts_->has_current_bounds && part.bounds.is_populated();
            visit(make_draw(level, material, part, level.mesh_lod, model_lod), has_bounds ? get_mask(part.bounds) : view_mask);
        }
    }

    /// @p key, one of the keys of @p draw, a draw of its own, with the references a new batch holds. Not valid when what the draw
    /// names was reloaded without the submesh.
    auto make_batch_key(const model_draw& draw, const batch_key_view& key) const -> batch_key;
    auto make_shadow_batch_key(const model_draw& draw, const shadow_batch_key_view& key) const -> shadow_batch_key;

private:
    friend class model_render_records;
    drawn_model(const model_render_records& records, uint32_t slot);

    /// The draw of @p part, one of @ref parts_.
    static auto make_draw(const model_draw_level& level,
                          const model_draw_material& material,
                          const model_draw_part& part,
                          uint32_t lod_index,
                          uint32_t model_lod) -> model_draw
    {
        return {level.shape,
                &material,
                part.world,
                part.prev_world,
                part.submesh_index,
                lod_index,
                model_lod,
                part.is_skinned,
                part.is_mirrored};
    }

    /// It waits for its materials or for the mesh of level @p model_lod.
    auto is_loading(uint32_t model_lod) const -> bool
    {
        return parts_ != nullptr && (parts_->is_loading || parts_->get_level(model_lod).is_loading);
    }
    /// It draws a deform stream of its own this frame: the morph pass gives it after the walk.
    auto is_morphed() const -> bool;
    auto get_sole_bounds() const -> const math::bbox&;

    const model_render_records* records_{};
    uint32_t slot_{0};
    /// At most one of the two; none for a model without records.
    const model_draw_record* sole_{};
    const model_draw_parts* parts_{};
};

/**
 * @brief What rendering reads of a scene's models, packed: a model_cull_record each, which the cameras and the shadow
 * casters are culled from, and a model_draw_record or model_draw_parts each, which say what they draw.
 *
 * model_system writes all of them once a frame, in the walk that brings every active model's pose, bounds and change
 * stamps up to date, so nothing has to report a change. They hold the enabled models that have a model to draw, each at
 * its place in the model components' pool: a slot, which stays the model's own for as long as it lives. A model added,
 * removed, activated or edited after the walk retires them (retire); get_current then writes them again.
 *
 * What looks for the models somewhere asks the index of their boxes (get_index) and opens the records of those it finds:
 * reading every record is for what needs every model.
 *
 * Lives in the registry context, so it dies with the scene.
 */
class model_render_records
{
public:
    /// The slot of what has no record.
    static constexpr uint32_t NO_SLOT = ~0u;

    model_render_records() = default;
    /// The registry context would copy it otherwise.
    model_render_records(const model_render_records&) = delete;
    auto operator=(const model_render_records&) -> model_render_records& = delete;

    /// The records of @p registry's models as they are now: written again from the components when no walk did it this
    /// frame, or when the models changed since. A layer or a transform changed since the walk is the next frame's. Call
    /// from the main thread.
    static auto get_current(entt::registry& registry) -> model_render_records&;

    /// The records kept with @p registry, out of date or not; null before the first pass.
    static auto find_kept(const entt::registry& registry) -> const model_render_records*
    {
        return registry.ctx().find<model_render_records>();
    }

    /// Has the next get_current write the records of @p registry again, for what the walk cannot see: a model or an
    /// activation that came or went, a model edited after the walk. Shaped for an entt on_construct / on_destroy sink,
    /// which is why the entity is unused.
    static void retire(entt::registry& registry, entt::entity entity);

    /// Starts writing the records of @p registry's models again. Until finish_pass they hold only the models written
    /// since.
    static auto begin_pass(entt::registry& registry) -> model_render_records&;

    /// Writes the records of an active model. Tasks may write different models at once.
    void write(entt::entity entity, const transform_component& transform_comp, const model_component& model_comp);

    /// Tells @p model_comp the last frame it was marked in (mark_rendered). For what asks the component whether it was
    /// rendered (model_component::was_used_last_frame): the animations, and the walk before it brings the pose up to
    /// date. Tasks may hand over to different models at once.
    void hand_over_mark(entt::entity entity, model_component& model_comp) const;

    /// Ends what begin_pass started: the records are those of this frame and of the models as they are now.
    void finish_pass();

    /// The number of slots, those without a model included.
    auto get_slot_count() const -> uint32_t
    {
        return uint32_t(records_.size());
    }

    /// The record at @p slot, or null when no model that can be drawn is there.
    auto find(uint32_t slot) const -> const model_cull_record*
    {
        return slot < records_.size() && records_[slot].pass == pass_ ? &records_[slot] : nullptr;
    }

    /// The model_cull_record::world_bounds of every record that has them measured, to find the slots in a view, in a
    /// light's reach or along a ray. Every slot a query gives has a record, until the records are written again.
    auto get_index() const -> const spatial::box_index&
    {
        return index_;
    }

    /// Counts the models that cast shadows on the layers of @p mask, for the statistics.
    auto count_shadow_casters(const layer_mask& mask) const -> uint32_t;

    /// The draw record at @p slot, or null when the model there is not one rigid submesh in one place.
    auto find_draw(uint32_t slot) const -> const model_draw_record*
    {
        return slot < draws_.size() && draws_[slot].pass == pass_ ? &draws_[slot] : nullptr;
    }

    /// The parts of the model at @p slot, or null when it has a draw record in their place.
    auto find_parts(uint32_t slot) const -> const model_draw_parts*
    {
        const auto* drawn = find_kept_parts(slot);
        return drawn != nullptr && drawn->pass == pass_ ? drawn : nullptr;
    }

    /// The model at @p slot, which has a record, to be drawn at the levels of detail @p model_lod and @p other_lod. Waits
    /// for what those need when some of it was still loading as the records were written, and writes them again. Call from
    /// the main thread.
    auto open(uint32_t slot, uint32_t model_lod, uint32_t other_lod) -> drawn_model
    {
        drawn_model opened(*this, slot);
        for(const uint32_t lod : {model_lod, other_lod})
        {
            if(opened.is_loading(lod))
            {
                load_level(slot, lod);
                opened = drawn_model(*this, slot);
            }
        }
        return opened;
    }
    auto open(uint32_t slot, uint32_t model_lod) -> drawn_model
    {
        return open(slot, model_lod, model_lod);
    }

    /// The entity of the model at @p slot, which has a record.
    auto get_entity(uint32_t slot) const -> entt::entity;

    /// Counts the submeshes of the model at @p slot at level of detail @p model_lod for the statistics: those @p view
    /// sees and the others, see-through ones included. A null @p view sees none. What is still loading counts as nothing.
    auto count_submeshes(uint32_t slot, uint32_t model_lod, const camera* view) const -> submesh_counts;

    /// The level of detail the shadow of the model at @p slot, which has a record and casts one, is drawn with where its
    /// bounds have the squared screen radius @p screen_radius_squared: the one model::compute_lod_index picks.
    auto pick_lod(uint32_t slot, const camera& cam, float screen_radius_squared, float extra_bias) const -> uint32_t;

    /// Asks for what drawing the models a few places behind @p index in a list reads (find_draw, find_parts), so that a
    /// loop over it does not wait for the memory of each in turn.
    /// @param get_slot The slot of the model at a place in the list; NO_SLOT for what is no model and past the end.
    template<typename GetSlot>
    void prefetch_draws(const GetSlot& get_slot, size_t index) const
    {
        // Models between two steps. Each step reads what the one before asked for.
        constexpr size_t STEP = 4;
        if(const uint32_t slot = get_slot(index + 3 * STEP); slot < draws_.size())
        {
            // All but the matrix, which collecting draws does not read.
            utils::prefetch(&draws_[slot].prev_world);
            utils::prefetch(&parts_[slot]);
        }
        if(const auto* drawn = find_kept_parts(get_slot(index + 2 * STEP)); drawn != nullptr)
        {
            utils::prefetch(drawn);
            utils::prefetch(&drawn->materials);
        }
        if(const auto* drawn = find_kept_parts(get_slot(index + STEP)); drawn != nullptr)
        {
            utils::prefetch(drawn->parts.data());
            utils::prefetch(drawn->materials.data());
        }
    }

    /// Marks the model at @p slot as rendered in @p frame. Its component hears of it from hand_over_mark.
    void mark_rendered(uint32_t slot, uint64_t frame)
    {
        marked_frames_[slot] = frame;
    }

private:
    friend class drawn_model;

    /// The records kept with @p registry, out of date or not.
    static auto of(entt::registry& registry) -> model_render_records&;

    /// Writes what the model at @p slot draws.
    void write_draw(uint32_t slot, const transform_component& transform_comp, const model_component& model_comp);
    /// Writes the draw record of the model at @p slot.
    /// @return False when the model is not one rigid submesh in one place, or is still loading.
    auto write_sole_draw(uint32_t slot, const math::mat4& world, const model_component& model_comp) -> bool;
    /// Writes the parts of the model at @p slot.
    void write_parts(uint32_t slot, const math::mat4& world, const model_component& model_comp);
    /// Waits for the materials of the model at @p slot and for the mesh of its level @p model_lod, and writes what it draws
    /// again.
    void load_level(uint32_t slot, uint32_t model_lod);
    /// The component of the model at @p slot, which has a record.
    auto get_component(uint32_t slot) const -> const model_component&;
    /// The parts kept for @p slot, of this pass or not; null when none were made for it.
    auto find_kept_parts(uint32_t slot) const -> const model_draw_parts*
    {
        return slot < parts_.size() ? parts_[slot].get() : nullptr;
    }

    /// Whether the records are of this frame and no model came, left or was edited since they were written.
    auto is_current() const -> bool;

    std::vector<model_cull_record> records_;
    /// See get_index.
    spatial::box_index index_;
    /// Apart from the cull records: a cull reads those of many models that it then turns down.
    std::vector<model_draw_record> draws_;
    /// Apart from the draw records: only the shadows of the models with has_tighter_bounds read them.
    std::vector<math::bbox> draw_bounds_;
    /// The render frame mark_rendered last marked each model in. Apart from the draw records: a shadow map that is kept
    /// marks its casters without drawing them.
    std::vector<uint64_t> marked_frames_;
    /// Made for the slots that need them, and kept: a model at rest keeps its parts from pass to pass.
    std::vector<std::unique_ptr<model_draw_parts>> parts_;
    entt::registry* registry_{};
    /// The model components' pool, whose places are the slots, and the layers of the entities.
    const entt::sparse_set* models_{};
    const entt::storage_for_t<layer_component>* layers_{};
    /// Counts the passes; 0 before the first.
    uint32_t pass_{0};
    /// The render frame of the last pass.
    uint64_t frame_{0};
    /// See retire.
    bool is_retired_{false};
};

inline drawn_model::drawn_model(const model_render_records& records, uint32_t slot)
    : records_(&records)
    , slot_(slot)
    , sole_(records.find_draw(slot))
    , parts_(sole_ == nullptr ? records.find_parts(slot) : nullptr)
{
}

inline auto drawn_model::get_sole_bounds() const -> const math::bbox&
{
    return records_->draw_bounds_[slot_];
}

} // namespace unravel
