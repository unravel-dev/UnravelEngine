#include "model_render_records.h"
#include "clusters/cluster_draw_list.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/engine.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/renderer.h>
#include <engine/threading/threader.h>

#include <concurrency/parallel.h>
#include <graphics/graphics.h>

#include <algorithm>

namespace unravel
{
namespace
{
/// Fewest models whose records are written across the frame pool: for fewer, waking the pool costs more than writing.
constexpr uint32_t MIN_PARALLEL_RECORD_WRITES = 1536;

/// Puts into @p record what the materials @p drawn draws with do to its shadow. They are only looked at while a graph material alive does
/// any of it.
void find_shadow_traits(const model& drawn, model_cull_record& record)
{
    record.is_shadow_animated = false;
    record.has_unbounded_shadow = false;
    if(!record.casts_shadow || (!graph_material::has_animated_shadows() && !graph_material::has_unbounded_shadows()))
    {
        return;
    }
    drawn.for_each_loaded_render_material(
        [&record](const material& mat)
        {
            if(const auto* graph = mat.safe_cast<graph_material>())
            {
                record.is_shadow_animated = record.is_shadow_animated || graph->is_shadow_animated();
                record.has_unbounded_shadow = record.has_unbounded_shadow || graph->has_unbounded_shadow();
            }
        });
}

/// Whether testing @p bounds against a view may tell more than testing @p model_bounds, which hold them: a turned model's
/// box is larger than its submesh's, others differ by rounding.
auto is_much_tighter(const math::bbox& bounds, const math::bbox& model_bounds) -> bool
{
    constexpr float MIN_TIGHTER_SHARE = 0.99f;
    const math::vec3 size = bounds.get_dimensions();
    const math::vec3 model_size = model_bounds.get_dimensions();
    return size.x + size.y + size.z < (model_size.x + model_size.y + model_size.z) * MIN_TIGHTER_SHARE;
}

auto make_parts_source(const math::mat4& world, const model_component& model_comp) -> model_parts_source
{
    const auto& pose = model_comp.get_submesh_transforms();
    return {pose.transforms.data(),
            model_comp.find_current_proxies(),
            model_comp.get_render_proxies().version,
            model_comp.get_skinning_pose_stamp(),
            pose.is_owner_mirrored,
            model_comp.has_motion(),
            world};
}

/// What places the submeshes of @p model_comp, which stands at @p world.
auto make_draw_pose(const math::mat4& world, const model_component& model_comp) -> model_draw_pose
{
    const bool is_moving = model_comp.has_motion();
    return {world,
            is_moving ? &model_comp.get_prev_world_transform() : nullptr,
            model_comp.get_submesh_transforms(),
            is_moving ? &model_comp.get_prev_submesh_transforms() : nullptr,
            model_comp.get_skinning_transforms(),
            model_comp.find_current_proxies()};
}

/// model_draw_material::takes_clusters of @p materials, those of a data group of @p drawn, whose levels are of one mesh.
auto takes_clusters(const model& drawn, const model::batch_materials& materials) -> bool
{
    const bool has_own_shadow = materials.shadow != nullptr && materials.shadow != materials.drawn;
    return !drawn.has_lod_settings() && can_draw_clusters(*materials.drawn) && (!has_own_shadow || can_draw_clusters(*materials.shadow));
}

/// What the material of data group @p group of @p drawn decides about batches; nothing while it is still loading. Call
/// under an epoch_domain::guard (model::find_batch_materials).
/// @param has_levels model_draw_parts::has_levels.
auto read_draw_material(const model& drawn, uint32_t group, bool has_levels) -> hpp::optional<model_draw_material>
{
    const auto materials = drawn.find_batch_materials(group);
    if(materials.is_loading)
    {
        return hpp::nullopt;
    }
    if(materials.drawn == nullptr)
    {
        return model_draw_material{};
    }
    const auto* graph = materials.drawn->safe_cast<graph_material>();
    const bool is_forward = graph != nullptr && graph->is_forward();
    const auto shadow = materials.shadow == materials.drawn ? get_shadow_batch_traits(materials.drawn, graph, false)
                                                            : get_shadow_batch_traits(materials.shadow, false);
    return model_draw_material{is_forward ? nullptr : materials.drawn,
                               materials.material_override,
                               shadow.draws_own_shadow ? materials.shadow : nullptr,
                               shadow.cull,
                               shadow.casts_shadow,
                               is_mirrored_batch(*materials.drawn, true),
                               is_forward,
                               !has_levels && takes_clusters(drawn, materials)};
}

/// Adds to @p drawn the parts of level @p mesh_lod of the mesh of @p handle.
/// @return Their range.
auto add_level(const asset_handle<mesh>& handle, const mesh* shape, uint32_t mesh_lod, const model_draw_pose& posed, model_draw_parts& drawn)
    -> model_draw_level
{
    model_draw_level level;
    level.shape = shape;
    level.mesh_lod = mesh_lod;
    level.first_part = uint32_t(drawn.parts.size());
    level.is_loading = shape == nullptr && handle.is_valid();
    if(shape != nullptr)
    {
        collect_draw_parts(*shape, mesh_lod, posed, drawn.parts);
        level.is_split = shape->get_submeshes_count(mesh_lod) > 1;
    }
    level.part_count = uint32_t(drawn.parts.size()) - level.first_part;
    return level;
}

/// Lists in @p drawn what a model of @p shown placed by @p posed draws at each of its levels. Call under an
/// epoch_domain::guard.
void collect_levels(const model& shown, const model_draw_pose& posed, model_draw_parts& drawn)
{
    drawn.parts.clear();
    drawn.levels.clear();
    drawn.common = {};
    if(const auto level_count = uint32_t(shown.get_lods().size()); level_count > 1)
    {
        drawn.has_levels = true;
        for(uint32_t lod = 0; lod < level_count; ++lod)
        {
            const auto& handle = shown.get_lod(lod);
            drawn.levels.push_back(add_level(handle, handle.look(), 0, posed, drawn));
        }
        return;
    }
    const auto& handle = shown.get_lod(0);
    const auto* shape = handle.look();
    drawn.has_levels = shape != nullptr && !shape->has_same_submeshes();
    if(!drawn.has_levels)
    {
        drawn.common = add_level(handle, shape, 0, posed, drawn);
        return;
    }
    // Kept as well: the mesh the levels are of (are_meshes_current).
    drawn.common.shape = shape;
    for(uint32_t lod = 0; lod < shape->get_lod_count(); ++lod)
    {
        drawn.levels.push_back(add_level(handle, shape, lod, posed, drawn));
    }
}

/// Whether the parts in @p drawn are of the meshes @p shown has now. Call under an epoch_domain::guard.
auto are_meshes_current(const model_draw_parts& drawn, const model& shown) -> bool
{
    const auto level_count = uint32_t(shown.get_lods().size());
    if(level_count <= 1)
    {
        return drawn.common.shape != nullptr && drawn.common.shape == shown.get_lod(0).look();
    }
    bool is_current = drawn.common.shape == nullptr && drawn.levels.size() == level_count;
    for(uint32_t lod = 0; is_current && lod < level_count; ++lod)
    {
        is_current = drawn.levels[lod].shape == shown.get_lod(lod).look();
    }
    return is_current;
}

/// Makes the parts in @p drawn those of @p model_comp in the pose of @p source. Call under an epoch_domain::guard.
void make_parts(const model_parts_source& source, const model_component& model_comp, model_draw_parts& drawn)
{
    drawn.source = source;
    drawn.has_current_bounds = source.proxies != nullptr;
    drawn.traits.is_moving = source.is_moving;
    drawn.traits.is_skinned = !model_comp.get_skinning_transforms().empty();
    // The parts the model places itself point at the matrix kept here.
    collect_levels(model_comp.get_drawn_model(), make_draw_pose(drawn.source.world, model_comp), drawn);
    drawn.group_count = 0;
    for(const auto& part : drawn.parts)
    {
        drawn.group_count = std::max(drawn.group_count, part.data_group + 1);
    }
}

/// Reads the materials of the parts in @p drawn, which are of @p shown. Call under an epoch_domain::guard.
void read_materials(const model& shown, model_draw_parts& drawn)
{
    drawn.materials.clear();
    drawn.is_loading = false;
    drawn.traits.has_forward = false;
    for(uint32_t group = 0; group < drawn.group_count; ++group)
    {
        const auto drawn_material = read_draw_material(shown, group, drawn.has_levels);
        drawn.is_loading = drawn.is_loading || !drawn_material;
        drawn.materials.push_back(drawn_material ? *drawn_material : model_draw_material{});
        drawn.traits.has_forward = drawn.traits.has_forward || drawn.materials.back().is_forward;
    }
}
} // namespace

auto model_render_records::of(entt::registry& registry) -> model_render_records&
{
    return registry.ctx().emplace<model_render_records>();
}

auto model_render_records::get_current(entt::registry& registry) -> model_render_records&
{
    if(auto& written = of(registry); written.is_current())
    {
        return written;
    }
    APP_SCOPE_PERF("Rendering/Rewrite Model Records");
    auto& records = begin_pass(registry);
    const auto view = registry.view<transform_component, model_component, active_component>();
    poolstl::for_each_entity_par(records.get_slot_count() >= MIN_PARALLEL_RECORD_WRITES,
                                 view,
                                 [&](entt::entity entity)
                                 {
                                     records.write(entity,
                                                   view.get<transform_component>(entity),
                                                   view.get<model_component>(entity));
                                 });
    records.finish_pass();
    return records;
}

auto model_render_records::begin_pass(entt::registry& registry) -> model_render_records&
{
    auto& records = of(registry);
    records.registry_ = &registry;
    records.models_ = &registry.storage<model_component>();
    records.layers_ = &registry.storage<layer_component>();
    records.records_.resize(records.models_->size());
    records.draws_.resize(records.models_->size());
    records.draw_bounds_.resize(records.models_->size());
    records.marked_frames_.resize(records.models_->size());
    records.parts_.resize(records.models_->size());
    records.index_.begin(records.get_slot_count());
    records.frame_ = gfx::get_render_frame();
    ++records.pass_;
    return records;
}

void model_render_records::write(entt::entity entity,
                                 const transform_component& transform_comp,
                                 const model_component& model_comp)
{
    const auto& drawn = model_comp.get_drawn_model();
    if(!model_comp.is_enabled() || !drawn.is_valid())
    {
        return;
    }
    const auto slot = uint32_t(models_->index(entity));
    auto& record = records_[slot];
    record.world_bounds = model_comp.get_world_bounds();
    record.shadow_change_frame = model_comp.get_change_stamps().get_last_change(render_interest::shadow_caster);
    record.cull_radius_squared = drawn.get_cull_radius_squared();
    record.layers = layers_->contains(entity) ? layers_->get(entity).layers.mask : int(layer_reserved::nothing_layer);
    record.is_static = model_comp.is_static();
    record.casts_shadow = model_comp.casts_shadow();
    // Only shadows pick a level from the record. A box not measured yet may be one of a mesh still loading, whose
    // levels are not known: nothing here waits for it.
    record.lods = record.casts_shadow && record.world_bounds.is_populated() ? drawn.get_lod_switches() : lod_switches{};
    find_shadow_traits(drawn, record);
    record.pass = pass_;
    // A model not measured yet is nowhere: no view and no light finds it.
    if(record.world_bounds.is_populated())
    {
        index_.set(slot, record.world_bounds);
    }
    write_draw(slot, transform_comp, model_comp);
}

void model_render_records::write_draw(uint32_t slot,
                                      const transform_component& transform_comp,
                                      const model_component& model_comp)
{
    // Held while the meshes and the materials are looked at in place.
    const asset_detail::epoch_domain::guard guard;
    const auto& world = transform_comp.get_transform_global().get_matrix();
    if(!write_sole_draw(slot, world, model_comp))
    {
        write_parts(slot, world, model_comp);
    }
}

auto model_render_records::write_sole_draw(uint32_t slot, const math::mat4& world, const model_component& model_comp) -> bool
{
    const auto& shown = model_comp.get_drawn_model();
    if(shown.get_lods().size() != 1 || model_comp.needs_morph_deform() || !model_comp.get_skinning_transforms().empty())
    {
        return false;
    }
    const auto* shape = shown.get_lod(0).look();
    const auto group = shape != nullptr ? shape->find_sole_submesh_group() : hpp::nullopt;
    if(!group || model_comp.get_submesh_transforms().get_transform_count(0) > 1)
    {
        return false;
    }
    const auto drawn_material = read_draw_material(shown, *group, false);
    if(!drawn_material)
    {
        return false;
    }
    auto& draw = draws_[slot];
    bool is_placed = false;
    for_each_draw_place(make_draw_pose(world, model_comp),
                        0,
                        [&](const model_draw_place& place)
                        {
                            draw.world = *place.world;
                            draw.prev_world = place.prev_world;
                            draw.is_mirrored = place.is_mirrored;
                            draw.casts_shadow = place.casts_shadow && drawn_material->casts_shadow;
                            is_placed = true;
                        });
    if(!is_placed)
    {
        return false;
    }
    draw.mesh_ptr = shape;
    draw.material = *drawn_material;
    draw.pass = pass_;
    const auto* proxies = model_comp.find_current_proxies();
    // One submesh in one place: the union of the instances' boxes is its box.
    draw.has_tighter_bounds = proxies != nullptr && proxies->has_instance_bounds() &&
                              is_much_tighter(proxies->instance_bounds_union, records_[slot].world_bounds);
    if(draw.has_tighter_bounds)
    {
        draw_bounds_[slot] = proxies->instance_bounds_union;
    }
    return true;
}

void model_render_records::write_parts(uint32_t slot, const math::mat4& world, const model_component& model_comp)
{
    if(parts_[slot] == nullptr)
    {
        parts_[slot] = std::make_unique<model_draw_parts>();
    }
    auto& drawn = *parts_[slot];
    const auto& shown = model_comp.get_drawn_model();
    const auto source = make_parts_source(world, model_comp);
    if(source.is_moving || !(drawn.source == source) || !are_meshes_current(drawn, shown))
    {
        make_parts(source, model_comp, drawn);
    }
    const bool may_pick_levels = !drawn.has_levels && drawn.common.is_split;
    drawn.lods = may_pick_levels ? shown.get_part_lod_switches(*drawn.common.shape) : lod_switches{};
    drawn.traits.may_morph = model_comp.needs_morph_deform();
    read_materials(shown, drawn);
    drawn.pass = pass_;
}

void model_render_records::load_level(uint32_t slot, uint32_t model_lod)
{
    APP_SCOPE_PERF("Rendering/Wait For Model");
    const auto& model_comp = get_component(slot);
    const auto& shown = model_comp.get_drawn_model();
    shown.get_lod(model_lod).get();
    for(const auto& shared : shown.get_shared_materials())
    {
        shared.get();
    }
    parts_[slot]->pass = 0;
    write_draw(slot, registry_->get<transform_component>(get_entity(slot)), model_comp);
}

auto model_render_records::get_component(uint32_t slot) const -> const model_component&
{
    // In the order of the pool, whose begin() is its last place.
    return static_cast<const entt::storage_for_t<model_component>&>(*models_).rbegin()[slot];
}

auto model_draw_ways::get_lone_skinning(const model_component& model_comp) const -> const std::vector<pose_mat4>&
{
    return batches_skinned ? model::get_empty_skinning() : model_comp.get_skinning_transforms();
}

auto drawn_model::is_morphed() const -> bool
{
    return records_->get_component(slot_).get_morph_deform_binding() != nullptr;
}

auto drawn_model::get_mesh(const model_draw& draw) const -> const asset_handle<mesh>&
{
    return records_->get_component(slot_).get_drawn_model().get_lod(draw.model_lod);
}

auto drawn_model::acquire_palette_rows(bool with_previous) const -> skinning_palette_buffer::model_rows
{
    const auto& model_comp = records_->get_component(slot_);
    const auto* previous = with_previous && model_comp.has_motion() ? &model_comp.get_prev_skinning_transforms() : nullptr;
    return engine::context().get_cached<renderer>().get_skinning_palettes().acquire(
        {*records_->registry_, records_->get_entity(slot_)},
        model_comp.get_skinning_transforms(),
        previous,
        model_comp.get_skinning_pose_stamp(),
        previous != nullptr ? model_comp.get_prev_skinning_pose_stamp() : 0,
        model_comp.get_skinning_changes());
}

namespace
{
/// What a new batch of draws like a model_draw holds references to.
struct draw_references
{
    std::shared_ptr<mesh> shape;
    material::sptr mat;
};

/// The references to the mesh of @p draw, one of @p shown, and to @p mat, its material; none when the mesh was reloaded
/// without the submesh.
auto find_draw_references(const model& shown, const model_draw& draw, const material* mat) -> draw_references
{
    auto shape = shown.get_lod(draw.model_lod).get();
    const auto* submesh = shape->get_submesh(draw.submesh_index, draw.lod_index);
    if(submesh == nullptr)
    {
        return {};
    }
    return {std::move(shape), mat != nullptr ? shown.get_batch_reference(submesh->data_group_id, mat) : nullptr};
}
} // namespace

auto drawn_model::make_batch_key(const model_draw& draw, const batch_key_view& key) const -> batch_key
{
    auto held = find_draw_references(records_->get_component(slot_).get_drawn_model(), draw, key.material_ptr);
    return {std::move(held.shape), std::move(held.mat), key.lod_index, key.submesh_index, key.is_mirrored};
}

auto drawn_model::make_shadow_batch_key(const model_draw& draw, const shadow_batch_key_view& key) const -> shadow_batch_key
{
    auto held = find_draw_references(records_->get_component(slot_).get_drawn_model(), draw, key.masked_graph);
    shadow_batch_key made(std::move(held.shape), key.lod_index, key.submesh_index, key.cull);
    made.masked_graph = std::move(held.mat);
    return made;
}

void model_render_records::hand_over_mark(entt::entity entity, model_component& model_comp) const
{
    // A model added since the last pass has no record yet, or takes the place and the mark of one that is gone.
    const auto slot = models_->index(entity);
    if(slot >= marked_frames_.size() || model_comp.is_newly_created())
    {
        return;
    }
    const uint64_t marked_frame = marked_frames_[slot];
    if(marked_frame > model_comp.get_last_render_frame())
    {
        model_comp.set_last_render_frame(marked_frame);
    }
}

void model_render_records::retire(entt::registry& registry, entt::entity /*entity*/)
{
    if(auto* records = registry.ctx().find<model_render_records>())
    {
        records->is_retired_ = true;
    }
}

void model_render_records::finish_pass()
{
    APP_SCOPE_PERF("Rendering/Finish Model Records");
    is_retired_ = false;
    index_.finish();
    if(auto upkeep = index_.start_upkeep())
    {
        engine::context().get_cached<threader>().pool->schedule("Model Index Upkeep", std::move(upkeep));
    }
}

auto model_render_records::is_current() const -> bool
{
    return pass_ != 0 && frame_ == gfx::get_render_frame() && !is_retired_;
}

auto model_render_records::count_shadow_casters(const layer_mask& mask) const -> uint32_t
{
    return uint32_t(std::count_if(records_.begin(),
                                  records_.end(),
                                  [&](const model_cull_record& record)
                                  {
                                      return record.pass == pass_ && record.casts_shadow_on(mask);
                                  }));
}

auto model_render_records::get_entity(uint32_t slot) const -> entt::entity
{
    return models_->data()[slot];
}

auto model_render_records::count_submeshes(uint32_t slot, uint32_t model_lod, const camera* view) const -> submesh_counts
{
    const auto draws = [](const model_draw_material& material)
    {
        return material.drawn != nullptr || material.is_forward;
    };
    submesh_counts counts;
    if(const auto* sole = find_draw(slot); sole != nullptr)
    {
        // Seen when its model is: the box is the same.
        (view != nullptr ? counts.visible : counts.culled) = draws(sole->material) ? 1 : 0;
        return counts;
    }
    const auto* drawn = find_parts(slot);
    if(drawn == nullptr)
    {
        return counts;
    }
    const auto level = drawn->get_level(model_lod);
    const auto count_parts = [&](const auto& is_seen)
    {
        for(const auto& part : drawn->get_parts(level))
        {
            if(draws(drawn->materials[part.data_group]))
            {
                ++(is_seen(part) ? counts.visible : counts.culled);
            }
        }
    };
    if(view == nullptr)
    {
        count_parts([](const model_draw_part& /*part*/) { return false; });
    }
    else
    {
        count_parts([seen = drawn->make_view(level, *view)](const model_draw_part& part) { return seen.sees(part.bounds); });
    }
    return counts;
}

auto model_render_records::pick_lod(uint32_t slot, const camera& cam, float screen_radius_squared, float extra_bias) const
    -> uint32_t
{
    const auto& record = records_[slot];
    if(record.lods.level_count != 0)
    {
        return record.lods.pick(screen_radius_squared, extra_bias);
    }
    return get_component(slot).get_drawn_model().compute_lod_index(record.world_bounds, cam, extra_bias);
}

} // namespace unravel
