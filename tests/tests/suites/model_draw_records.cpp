/*
 * Validation suite for drawing models from their packed records (model_draw_record), on bgfx's Noop renderer.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "model draw records"
 *
 * A draw record says what a model of one rigid submesh in one place draws, and the parts of a model (model_draw_parts)
 * what every other one does. Each is held against the draws worked out from the model's component, mesh and materials,
 * one submesh at a time:
 *   - the batch, the matrix, the last frame's matrix and the per-instance material, for plain, turned, mirrored and
 *     moving models, placed by themselves or by nodes, some hidden or without a shadow, at every level of detail, in
 *     several views and shadow views;
 *   - masked, two-sided, see-through, overridden and missing materials, and one reloaded in place;
 *   - skinned and half skinned models, one with morph targets, one of several mesh assets, one whose levels have other
 *     submeshes, and one whose boxes are out of date;
 *   - a view waits for the mesh or the material that was still loading when the records were written;
 *   - the parts of a model at rest stay as they are, and are made again after any change, also of the model in their slot;
 *   - a turned model's record says that its submesh's own box is tighter, and holds that box;
 *   - the mark of a rendered model waits in its record until something asks: the walk, or an animation before it;
 *   - which submeshes a pass batches and which it draws one by one, for every setting of the batching;
 *   - what decides whether a submesh is drawn from clusters reaches its draws.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"

#include <engine/animation/ecs/components/animation_component.h>
#include <engine/animation/ecs/systems/animation_system.h>
#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/systems/model_system.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/material_graph/standard_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_shape.h>
#include <engine/rendering/model_render_records.h>
#include <engine/rendering/morph_targets.h>
#include <engine/rendering/shadow.h>
#include <graphics/graphics.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{
const std::string DRAW_RECORD_KEY = "engine:/embedded/model_draw_records_test/";

/// What a model is drawn from.
enum class recorded : uint8_t
{
    /// A draw record.
    draw,
    /// Parts.
    parts,
};

struct draw_case
{
    std::string name;
    entt::handle entity;
    recorded expected{recorded::draw};
};

auto publish(const std::string& name, mesh::load_data data) -> asset_handle<mesh>
{
    return publish_mesh(DRAW_RECORD_KEY + name, std::move(data));
}

/// Places submeshes of @p data under a root: a node "Part i" for each of @p submeshes, @p step apart from @p first.
void place_submeshes(mesh::load_data& data, const std::vector<uint32_t>& submeshes, const math::vec3& first, float step)
{
    data.root_node = std::make_unique<mesh::armature_node>();
    data.root_node->name = "Root";
    for(size_t i = 0; i < submeshes.size(); ++i)
    {
        auto part = std::make_unique<mesh::armature_node>();
        part->name = "Part " + std::to_string(i);
        part->local_transform.set_translation(first + math::vec3(step * float(i), 0.0f, 0.0f));
        part->submeshes = {submeshes[i]};
        data.root_node->children.push_back(std::move(part));
    }
}

/// A cube whose submesh @p place_count nodes place.
auto make_placed_cube(uint32_t place_count) -> mesh::load_data
{
    auto data = make_shape_data(mesh_shape_kind::cube);
    place_submeshes(data, std::vector<uint32_t>(place_count, 0), math::vec3(0.0f, 2.0f, 0.0f), 1.0f);
    return data;
}

/// @p kind cut in two submeshes of one data group, which no node places.
auto make_halved(mesh_shape_kind kind) -> mesh::load_data
{
    auto data = make_shape_data(kind);
    auto& first = data.submeshes.front();
    first.face_count /= 2;
    auto second = first;
    second.face_start = int32_t(first.face_count);
    data.submeshes.push_back(second);
    return data;
}

/// @p kind cut in two submeshes, each of a data group and under a node of its own, the second one in two places.
auto make_prop(mesh_shape_kind kind) -> mesh::load_data
{
    auto data = make_halved(kind);
    data.submeshes.back().data_group_id = 1;
    data.material_count = 2;
    place_submeshes(data, {0, 1, 1}, math::vec3(0.0f, 0.5f, 0.0f), 3.0f);
    return data;
}

auto make_skinned_cube() -> mesh::load_data
{
    auto data = make_placed_cube(1);
    skin_to_bone(data, "Part 0");
    return data;
}

/// make_prop, skinned to its first node: whole, or without its second submesh.
auto make_skinned_prop() -> mesh::load_data
{
    auto data = make_prop(mesh_shape_kind::cube);
    skin_to_bone(data, "Part 0");
    return data;
}

auto make_half_skinned_prop() -> mesh::load_data
{
    auto data = make_prop(mesh_shape_kind::cube);
    data.submeshes.front().skinned = true;
    skin_to_bone(data, "Part 0", false);
    return data;
}

auto make_morphed_cube() -> mesh::load_data
{
    auto data = make_shape_data(mesh_shape_kind::cube);
    morph_target_builder builder;
    builder.add("Open", 0.0f, {{0, math::vec3(0.0f, 0.25f, 0.0f), math::vec3(0.0f)}});
    data.morph_targets = builder.build(0.0f, 0.0f);
    return data;
}

auto make_leveled(mesh::load_data data) -> mesh::load_data
{
    check(mesh::generate_lods_for_load_data(data, mesh::generate_default_lod_configs(data, 0.05f)), "the shape gets levels");
    return data;
}

/// make_prop with levels, the last of which lost a submesh.
auto make_uneven_levels() -> mesh::load_data
{
    auto data = make_leveled(make_prop(mesh_shape_kind::sphere));
    data.lods.back().submeshes.pop_back();
    return data;
}

auto publish(const std::string& name, std::shared_ptr<material> mat) -> asset_handle<material>
{
    const auto handle = publish_asset(DRAW_RECORD_KEY + name, std::move(mat));
    handle.get();
    return handle;
}

auto make_see_through_material() -> std::shared_ptr<material>
{
    material_graph graph;
    ensure_material_graph_output(graph);
    set_material_graph_blend_mode(graph, material_blend_mode::translucent);
    auto result = std::make_shared<graph_material>();
    result->set_graph(graph);
    return result;
}

auto make_waving_material() -> std::shared_ptr<material>
{
    material_graph graph;
    ensure_material_graph_output(graph);
    auto& output = graph.nodes[size_t(find_material_graph_output(graph))];
    get_or_add_material_graph_input(output, "world_position_offset", {}).value = math::vec4(0.0f, 0.5f, 0.0f, 0.0f);
    auto result = std::make_shared<graph_material>();
    result->set_graph(graph);
    return result;
}

auto make_drawn_model(const asset_handle<mesh>& shape, const asset_handle<material>& mat) -> model
{
    model result;
    result.set_lod(shape, 0);
    result.set_shared_material(mat, 0);
    return result;
}

/// @p shape drawn with one material a data group.
auto make_prop_model(const asset_handle<mesh>& shape, const asset_handle<material>& first, const asset_handle<material>& second) -> model
{
    auto result = make_drawn_model(shape, first);
    result.set_shared_material(second, 1);
    return result;
}

/// Models of every kind, and their records.
struct draw_scene
{
    draw_scene() : scn("model draw records")
    {
    }

    auto add(const std::string& name, const model& drawn, recorded expected = recorded::draw) -> entt::handle
    {
        auto entity = add_model_entity(scn, name, math::vec3(3.0f * float(cases.size()), 1.0f, 20.0f), drawn);
        cases.push_back({name, entity, expected});
        return entity;
    }

    /// One frame's walk, with the matrices of the last frame recorded.
    void walk()
    {
        gfx::frame();
        model_component::request_velocity_recording(gfx::get_render_frame());
        system.on_frame_update(scn, frame_times{});
        system.on_frame_before_render(scn, frame_times{});
    }

    /// The walk of a frame in which a view draws every model: the poses of models no view draws are left as they are.
    void walk_drawn()
    {
        walk();
        auto& records = model_render_records::get_current(*scn.registry);
        for(const auto& each : cases)
        {
            records.mark_rendered(find_slot(each.entity), gfx::get_render_frame());
        }
    }

    auto find_slot(entt::handle entity) const -> uint32_t
    {
        return uint32_t(scn.registry->storage<model_component>().index(entity.entity()));
    }

    /// The draw record of the model as it is now, or null.
    auto find_draw(entt::handle entity) const -> const model_draw_record*
    {
        return model_render_records::get_current(*scn.registry).find_draw(find_slot(entity));
    }

    /// The parts of the model as it is now, or null.
    auto find_parts(entt::handle entity) const -> const model_draw_parts*
    {
        return model_render_records::get_current(*scn.registry).find_parts(find_slot(entity));
    }

    scene scn;
    model_system system;
    std::vector<draw_case> cases;
};

auto is_same_matrix(const math::mat4* a, const math::mat4* b) -> bool
{
    return a == nullptr || b == nullptr ? a == b : *a == *b;
}

/// What was added to batches: every instance beside a view of its batch's key.
template<typename Key>
using added_instances = std::vector<std::pair<decltype(std::declval<const Key&>().view()), batch_instance>>;

/// Whether @p a and @p b list the same instances of the same batches, those of a batch in the same order.
template<typename Added>
auto is_same_list(const Added& a, const Added& b) -> bool
{
    if(a.size() != b.size())
    {
        return false;
    }
    std::vector<bool> is_taken(b.size(), false);
    for(const auto& [key, instance] : a)
    {
        size_t place = 0;
        while(place < b.size() && (is_taken[place] || !(b[place].first == key)))
        {
            ++place;
        }
        if(place == b.size())
        {
            return false;
        }
        is_taken[place] = true;
        const auto& other = b[place].second;
        if(!is_same_matrix(instance.world_transform_ptr, other.world_transform_ptr) ||
           !is_same_matrix(instance.prev_world_transform_ptr, other.prev_world_transform_ptr) ||
           instance.material_override != other.material_override || instance.palette_row != other.palette_row)
        {
            return false;
        }
    }
    return true;
}

/// A camera at @p position that looks along +z.
auto make_view(const math::vec3& position) -> camera
{
    camera view;
    view.set_viewport_size({1280, 720});
    view.set_fov(60.0f);
    view.set_near_clip(0.1f);
    view.set_far_clip(1000.0f);
    view.look_at(position, position + math::vec3(0.0f, 0.0f, 1.0f));
    return view;
}

/// The views a shadow is cast into.
struct shadow_views
{
    std::vector<math::frustum> frustums;

    auto get_count() const -> uint8_t
    {
        return uint8_t(frustums.size());
    }
    auto get_mask(const math::bbox& bounds, uint8_t candidates = ALL_SHADOW_VIEWS) const -> uint8_t
    {
        std::array<shadow_caster_view, 8> views;
        std::transform(frustums.begin(),
                       frustums.end(),
                       views.begin(),
                       [](const math::frustum& frustum) { return shadow_caster_view{&frustum}; });
        return compute_shadow_view_mask(views.data(), get_count(), bounds, {}, candidates);
    }
};

/// Where a submesh of a model stands, worked out one submesh at a time from its component, its mesh and its materials.
struct placed_submesh
{
    const math::mat4* world{};
    const math::mat4* prev_world{};
    const math::bbox* bounds{};
    bool is_mirrored{false};
    bool casts_shadow{true};
};

/// What a model draws, worked out without its records: what those must say.
class drawn_by_hand
{
public:
    drawn_by_hand(entt::handle entity, uint32_t model_lod)
        : model_comp_(entity.get<model_component>())
        , shown_(model_comp_.get_drawn_model())
        , world_(entity.get<transform_component>().get_transform_global().get_matrix())
        , shape_(shown_.get_lod(model_lod).get())
        , level_(shown_.get_lods().size() == 1 ? model_lod : 0)
    {
    }

    /// The submeshes the G-buffer of @p view draws, the skinned ones or the others.
    auto list_drawn(bool is_skinned, const camera& view) const -> added_instances<batch_key>
    {
        added_instances<batch_key> result;
        for_each_placed(is_skinned,
                        [&](uint32_t submesh_index, uint32_t slot, const placed_submesh& placed)
                        {
                            const auto own = shown_.get_render_material(slot);
                            const bool is_outside = shape_->get_submeshes_count(level_) > 1 && placed.bounds != nullptr &&
                                                    !view.get_frustum().test_aabb(*placed.bounds);
                            if(is_outside || !own || is_see_through(*own))
                            {
                                return;
                            }
                            const auto shared = shown_.get_shared_material(slot).get();
                            const bool is_shared = own != shared && get_instance(slot).get_resolved_shares_draw();
                            const batch_key key(shape_,
                                                is_shared ? shared : own,
                                                pick_level(placed, view),
                                                submesh_index,
                                                placed.is_mirrored);
                            batch_instance instance(placed.world);
                            instance.prev_world_transform_ptr = placed.prev_world;
                            instance.material_override = is_shared ? own.get() : nullptr;
                            instance.palette_row = is_skinned ? submesh_index : 0;
                            result.push_back({key.view(), instance});
                        });
        return result;
    }

    /// The submeshes cast into view @p view_index of @p views.
    auto list_cast(bool is_skinned, const shadow_views& views, uint8_t view_index) const -> added_instances<shadow_batch_key>
    {
        added_instances<shadow_batch_key> result;
        const uint8_t model_mask = views.get_mask(model_comp_.get_world_bounds());
        for_each_placed(is_skinned,
                        [&](uint32_t submesh_index, uint32_t slot, const placed_submesh& placed)
                        {
                            const uint8_t mask = placed.bounds != nullptr ? views.get_mask(*placed.bounds, model_mask) : model_mask;
                            const auto own = shown_.get_render_material(slot);
                            const auto shared = shown_.get_shared_material(slot).get();
                            const auto mat = own != shared && get_instance(slot).get_resolved_shares_shadow() ? shared : own;
                            if(!mat || !placed.casts_shadow || (mask & (1u << view_index)) == 0u)
                            {
                                return;
                            }
                            const auto key = make_shadow_batch_key(shape_, level_, submesh_index, mat, placed.is_mirrored);
                            if(key.is_valid())
                            {
                                batch_instance instance(placed.world);
                                instance.palette_row = is_skinned ? submesh_index : 0;
                                result.push_back({key.view(), instance});
                            }
                        });
        return result;
    }

    auto has_see_through() const -> bool
    {
        bool result = false;
        const auto look = [&](uint32_t, uint32_t slot, const placed_submesh&)
        {
            const auto own = shown_.get_render_material(slot);
            result = result || (own && is_see_through(*own));
        };
        for_each_placed(false, look);
        for_each_placed(true, look);
        return result;
    }

private:
    static auto is_see_through(const material& mat) -> bool
    {
        const auto* graph = mat.safe_cast<graph_material>();
        return graph != nullptr && graph->is_forward();
    }

    auto get_instance(uint32_t slot) const -> const material_instance&
    {
        return shown_.get_material_instances()[slot];
    }

    /// The level of the mesh the submesh is drawn at: the model's, or the coarser one it would have by itself.
    auto pick_level(const placed_submesh& placed, const camera& view) const -> uint32_t
    {
        const bool has_level = shown_.get_lods().size() == 1 && !shown_.get_lod_override_enabled() &&
                               shape_->has_same_submeshes() && shape_->get_submeshes_count(level_) > 1 && placed.bounds != nullptr;
        // Without the model's bias, which is part of the level it was given.
        return has_level ? std::max(shown_.compute_lod_index(*placed.bounds, view, -shown_.get_lod_selection_bias()), level_) : level_;
    }

    template<typename Visitor>
    void for_each_placed(bool is_skinned, const Visitor& visit) const
    {
        const auto& submeshes = shape_->get_submeshes(level_);
        for(uint32_t submesh_index = 0; submesh_index < submeshes.size(); ++submesh_index)
        {
            const auto& submesh = *submeshes[submesh_index];
            if(submesh.skinned != is_skinned)
            {
                continue;
            }
            const auto& pose = model_comp_.get_submesh_transforms();
            const auto place_count = pose.get_transform_count(submesh_index);
            const auto* proxies = model_comp_.find_current_proxies();
            if(is_skinned)
            {
                const auto& palettes = model_comp_.get_skinning_transforms();
                if(submesh_index < palettes.size() && !palettes[submesh_index].transforms.empty() &&
                   (place_count == 0 || pose.find_active_instance(submesh_index, 0) != nullptr))
                {
                    visit(submesh_index,
                          submesh.data_group_id,
                          placed_submesh{&world_,
                                         nullptr,
                                         proxies != nullptr ? proxies->get_skinned_bounds(submesh_index) : nullptr,
                                         math::is_mirrored(palettes[submesh_index].transforms.front()),
                                         place_count == 0 || pose.submesh_to_transform_indices[submesh_index][0].casts_shadow});
                }
                continue;
            }
            const bool is_moving = model_comp_.has_motion();
            for(uint32_t place = 0; place < std::max<size_t>(place_count, 1); ++place)
            {
                const auto* world = place_count == 0 ? &world_ : pose.get_transform(submesh_index, place);
                if(world == nullptr)
                {
                    continue;
                }
                const auto* prev_world =
                    place_count == 0 ? &model_comp_.get_prev_world_transform()
                                     : &model_comp_.get_prev_submesh_transforms()[size_t(world - pose.transforms.data())];
                visit(submesh_index,
                      submesh.data_group_id,
                      placed_submesh{world,
                                     is_moving ? prev_world : nullptr,
                                     proxies != nullptr ? proxies->get_instance_bounds(submesh_index, place) : nullptr,
                                     math::is_mirrored(*world),
                                     place_count == 0 || pose.submesh_to_transform_indices[submesh_index][place].casts_shadow});
            }
        }
    }

    const model_component& model_comp_;
    const model& shown_;
    const math::mat4& world_;
    std::shared_ptr<mesh> shape_;
    uint32_t level_{0};
};

/// Holds what the records of @p drawn say the G-buffer of @p view draws against @p by_hand.
void check_drawn(const drawn_model& drawn,
                 uint32_t model_lod,
                 const drawn_by_hand& by_hand,
                 const camera& view,
                 const std::string& what)
{
    for(const bool is_skinned : {false, true})
    {
        added_instances<batch_key> added;
        drawn.for_each_drawn(model_lod,
                               view,
                               [&](const model_draw& draw)
                               {
                                   if(draw.is_skinned != is_skinned)
                                   {
                                       return;
                                   }
                                   batch_instance instance(draw.world);
                                   instance.prev_world_transform_ptr = draw.prev_world;
                                   instance.material_override = draw.material->material_override;
                                   instance.palette_row = is_skinned ? draw.submesh_index : 0;
                                   added.push_back({draw.get_key(), instance});
                                   const auto key = drawn.make_batch_key(draw, draw.get_key());
                                   check(key.is_valid() && key.view() == draw.get_key(), what + ": a new batch gets the key of its first instance");
                                   check(drawn.make_batch_key(draw, draw.get_cluster_key()).view() == draw.get_cluster_key(),
                                         what + ": so does a new one of clusters");
                               });
        check(is_same_list(added, by_hand.list_drawn(is_skinned, view)),
              what + (is_skinned ? ": the skinned draws" : ": the rigid draws"));
    }
}

/// Holds the counts the statistics take of the model at @p slot, seen by @p view, against what the G-buffer draws of it.
void check_counts(const model_render_records& records,
                  uint32_t slot,
                  const drawn_model& drawn,
                  uint32_t model_lod,
                  const camera& view,
                  const std::string& what)
{
    uint32_t drawn_count = 0;
    drawn.for_each_drawn(model_lod, view, [&](const model_draw& /*draw*/) { ++drawn_count; });
    const auto seen = records.count_submeshes(slot, model_lod, &view);
    const auto unseen = records.count_submeshes(slot, model_lod, nullptr);
    // What the translucency pass draws in place of the G-buffer is visible too.
    check(drawn.get_traits().has_forward ? seen.visible >= drawn_count : seen.visible == drawn_count,
          what + ": the statistics count the submeshes the view draws");
    check(unseen.visible == 0 && seen.visible + seen.culled == unseen.culled,
          what + ": and as culled all the others");
}

/// Holds what the records of @p drawn, which has the world box @p world_bounds, say it casts into @p views against @p by_hand.
void check_cast(const drawn_model& drawn,
                const math::bbox& world_bounds,
                uint32_t model_lod,
                const drawn_by_hand& by_hand,
                const shadow_views& views,
                const std::string& what)
{
    for(const bool is_skinned : {false, true})
    {
        std::vector<added_instances<shadow_batch_key>> cast(views.get_count());
        drawn.for_each_cast(model_lod,
                              views.get_mask(world_bounds),
                              [&](const math::bbox& bounds)
                              {
                                  return views.get_mask(bounds);
                              },
                              [&](const model_draw& draw, uint8_t view_mask)
                              {
                                  if(draw.is_skinned != is_skinned)
                                  {
                                      return;
                                  }
                                  batch_instance instance(draw.world);
                                  instance.palette_row = is_skinned ? draw.submesh_index : 0;
                                  for(uint8_t view = 0; view < views.get_count(); ++view)
                                  {
                                      if((view_mask & (1u << view)) != 0u)
                                      {
                                          cast[view].push_back({draw.get_shadow_key(), instance});
                                      }
                                  }
                                  const auto key = drawn.make_shadow_batch_key(draw, draw.get_shadow_key());
                                  check(key.is_valid() && key.view() == draw.get_shadow_key(),
                                        what + ": a new shadow batch gets the key of its first instance");
                                  check(drawn.make_shadow_batch_key(draw, draw.get_cluster_shadow_key()).view() == draw.get_cluster_shadow_key(),
                                        what + ": so does a new one of clusters");
                              });
        for(uint8_t view = 0; view < views.get_count(); ++view)
        {
            check(is_same_list(cast[view], by_hand.list_cast(is_skinned, views, view)),
                  what + ", shadow view " + std::to_string(view) + (is_skinned ? ": the skinned casts" : ": the rigid casts"));
        }
    }
}

/// Holds every model's records against what it draws by hand, at each of its levels, in views that see it whole, cut
/// through it, see it from afar and look away from it.
void check_draws(draw_scene& drawn, const std::string& when)
{
    auto& records = model_render_records::get_current(*drawn.scn.registry);
    for(const auto& each : drawn.cases)
    {
        const std::string what = each.name + ", " + when;
        const uint32_t slot = drawn.find_slot(each.entity);
        const auto& model_comp = each.entity.get<model_component>();
        const auto& shown = model_comp.get_drawn_model();
        const math::vec3 position = each.entity.get<transform_component>().get_position_global();
        const std::vector<camera> views{make_view(position - math::vec3(-3.0f, 0.0f, 12.0f)),
                                        make_view(position - math::vec3(4.5f, 0.0f, 6.0f)),
                                        make_view(position - math::vec3(0.0f, 0.0f, 250.0f)),
                                        make_view(position + math::vec3(0.0f, 0.0f, 50.0f))};
        shadow_views casts;
        for(const auto& view : views)
        {
            casts.frustums.push_back(view.get_frustum());
        }
        for(uint32_t model_lod = 0; model_lod < shown.get_lods_count(); ++model_lod)
        {
            const auto opened = records.open(slot, model_lod);
            const std::string level = what + ", level " + std::to_string(model_lod);
            const drawn_by_hand by_hand(each.entity, model_lod);
            for(size_t i = 0; i < views.size(); ++i)
            {
                const std::string seen_from = level + ", view " + std::to_string(i);
                check_drawn(opened, model_lod, by_hand, views[i], seen_from);
                check_counts(records, slot, opened, model_lod, views[i], seen_from);
            }
            check_cast(opened, records.find(slot)->world_bounds, model_lod, by_hand, casts, level);
            const auto traits = opened.get_traits();
            check(traits.has_forward == by_hand.has_see_through(), level + ": the records say whether a part is see-through");
            check(traits.is_moving == model_comp.has_motion() && traits.may_morph == model_comp.needs_morph_deform() &&
                      traits.is_skinned == !model_comp.get_skinning_transforms().empty(),
                  level + ": and whether the model moves, morphs and is skinned");
        }
        check((records.find_draw(slot) != nullptr) == (each.expected == recorded::draw) &&
                  (records.find_parts(slot) != nullptr) == (each.expected == recorded::parts),
              what + ": it has a draw record when it is one rigid submesh in one place, else parts");
    }
}

auto add_scaled(draw_scene& drawn,
                const std::string& name,
                const model& shown,
                const math::vec3& scale,
                recorded expected = recorded::draw) -> entt::handle
{
    auto entity = drawn.add(name, shown, expected);
    entity.get<transform_component>().set_scale_local(scale);
    return entity;
}

/// An instance of @p shown whose slot overrides its shared material's color and, when @p splits, its tiling, which gives
/// it a batch of its own.
void add_overridden(draw_scene& drawn, const std::string& name, const model& shown, bool splits)
{
    auto& model_comp = drawn.add(name, shown).get<model_component>();
    check(model_comp.set_material_instance_parameter(0, "Base Color", math::vec4(1.0f, 0.0f, 0.0f, 0.5f)), name + ": a color");
    check(!splits || model_comp.set_material_instance_parameter(0, "Tiling", math::vec4(2.0f, 2.0f, 0.0f, 0.0f)),
          name + ": a tiling");
}

auto make_masked_material() -> std::shared_ptr<material>
{
    standard_surface cut_out;
    cut_out.alpha = alpha_mode::mask;
    return make_standard_material(cut_out);
}

auto make_two_sided_material() -> std::shared_ptr<material>
{
    standard_surface sheet;
    sheet.cull = cull_type::none;
    return make_standard_material(sheet);
}

/// Materials that batch in every way a draw can.
struct draw_materials
{
    asset_handle<material> plain = publish("plain", make_standard_material({}));
    asset_handle<material> masked = publish("masked", make_masked_material());
    asset_handle<material> two_sided = publish("two_sided", make_two_sided_material());
    asset_handle<material> see_through = publish("see_through", make_see_through_material());
    asset_handle<material> reloading = publish("reloading", make_standard_material({}));
};

void test_records_draw_what_the_components_do()
{
    std::printf("test_records_draw_what_the_components_do\n");
    const auto cube = publish("cube", make_shape_data(mesh_shape_kind::cube));
    const auto placed = publish("placed", make_placed_cube(1));
    const auto [plain, masked, two_sided, see_through, reloading] = draw_materials{};
    const math::vec3 mirror(-1.0f, 2.0f, 1.0f);

    draw_scene drawn;
    drawn.add("a cube", make_drawn_model(cube, plain));
    const auto turned = drawn.add("a turned cube", make_drawn_model(cube, plain));
    turned.get<transform_component>().set_rotation_euler_global(math::vec3(30.0f, 40.0f, 0.0f));
    const auto mover = drawn.add("a cube that will move", make_drawn_model(cube, plain));
    add_scaled(drawn, "a mirrored cube", make_drawn_model(cube, plain), mirror);
    add_scaled(drawn, "a mirrored two-sided cube", make_drawn_model(cube, two_sided), mirror);
    add_scaled(drawn, "a mirrored masked cube", make_drawn_model(cube, masked), mirror);
    drawn.add("a masked cube", make_drawn_model(cube, masked));
    drawn.add("a see-through cube", make_drawn_model(cube, see_through));
    const auto sphere = drawn.add("a sphere with levels", make_drawn_model(publish("sphere", make_leveled(make_shape_data(mesh_shape_kind::sphere))), plain));
    const auto node_mover = drawn.add("a node-placed cube that will move", make_drawn_model(placed, plain));
    add_scaled(drawn, "a mirrored node-placed cube", make_drawn_model(placed, plain), mirror);
    add_overridden(drawn, "a recolored cube", make_drawn_model(cube, plain), false);
    add_overridden(drawn, "a recolored masked cube", make_drawn_model(cube, masked), false);
    add_overridden(drawn, "a retiled cube", make_drawn_model(cube, plain), true);
    const auto reloaded_cube = drawn.add("a cube whose material reloads", make_drawn_model(cube, reloading));
    drawn.add("a halved cube", make_drawn_model(publish("halved", make_halved(mesh_shape_kind::cube)), plain), recorded::parts);
    drawn.add("a cube in two places", make_drawn_model(publish("two_places", make_placed_cube(2)), plain), recorded::parts);
    drawn.add("a skinned cube", make_drawn_model(publish("skinned", make_skinned_cube()), plain), recorded::parts);
    const auto morphed = publish("morphed", make_morphed_cube());
    drawn.add("a cube with morph targets at rest", make_drawn_model(morphed, plain));
    drawn.add("a morphed cube", make_drawn_model(morphed, plain), recorded::parts).get<model_component>().set_morph_weight("Open", 1.0f);
    auto two_assets = make_drawn_model(cube, plain);
    two_assets.set_lod(publish("far_cube", make_shape_data(mesh_shape_kind::cube)), 1);
    drawn.add("a cube of two mesh assets", two_assets, recorded::parts);
    drawn.add("a skinned prop", make_prop_model(publish("skinned_prop", make_skinned_prop()), plain, masked), recorded::parts);
    drawn.add("a half skinned prop", make_prop_model(publish("half_skinned", make_half_skinned_prop()), plain, two_sided), recorded::parts);
    add_scaled(drawn, "a mirrored half skinned prop", make_prop_model(publish("half_skinned", make_half_skinned_prop()), plain, plain), mirror, recorded::parts);
    drawn.add("a prop whose far level has one submesh", make_prop_model(publish("uneven_levels", make_uneven_levels()), plain, masked), recorded::parts);
    drawn.add("a cube without a material", make_drawn_model(cube, {}));
    check(sphere.get<model_component>().get_model().get_lods().front().get()->get_lod_count() > 1,
          "the sphere has several levels");

    drawn.walk_drawn();
    check_draws(drawn, "first frame");
    drawn.walk_drawn();
    check_draws(drawn, "at rest");
    for(auto entity : {mover, node_mover})
    {
        const math::mat4 before = drawn.find_draw(entity)->world;
        entity.get<transform_component>().move_by_global(math::vec3(0.5f, 0.0f, 0.0f));
        drawn.walk_drawn();
        const auto* draw = drawn.find_draw(entity);
        check(draw->prev_world != nullptr && *draw->prev_world == before && draw->world != before,
              "a moved model's record holds where it was and where it is");
        check_draws(drawn, "one moving");
    }
    drawn.walk_drawn();
    drawn.walk_drawn();
    check(drawn.find_draw(mover)->prev_world == nullptr,
          "a model at rest again has no matrix of the last frame");
    check_draws(drawn, "at rest again");

    // A reload puts another object behind the handle; the record must name the one a batch will hold.
    const std::shared_ptr<material> reloaded = make_masked_material();
    reload_asset(reloading, reloaded);
    drawn.walk_drawn();
    check(drawn.find_draw(reloaded_cube)->material.drawn == reloaded.get(),
          "the record names the reloaded material");
    check_draws(drawn, "one material reloaded");

    // Edited after the walk: the records are written again for the view that asks.
    mover.get<model_component>().set_model(make_drawn_model(placed, masked));
    turned.get<model_component>().set_model(make_drawn_model(cube, masked));
    check_draws(drawn, "two models swapped after the walk");
}

/// The node entity that places part @p index of a model made of make_prop.
auto find_part_node(entt::handle entity, size_t index) -> entt::handle
{
    const auto& model_comp = entity.get<model_component>();
    const int node_index = model_comp.get_armature_index_by_name_cached("Part " + std::to_string(index));
    require(node_index >= 0, "the model has a node for each part");
    return model_comp.get_armature_by_index(size_t(node_index));
}

void test_parts_draw_what_the_components_do()
{
    std::printf("test_parts_draw_what_the_components_do\n");
    const auto prop = publish("prop", make_prop(mesh_shape_kind::cube));
    const auto leveled = publish("leveled_prop", make_leveled(make_prop(mesh_shape_kind::sphere)));
    const auto [plain, masked, two_sided, see_through, reloading] = draw_materials{};
    check(leveled.get()->get_lod_count() > 1 && leveled.get()->has_same_submeshes(), "the prop has levels of the same submeshes");

    draw_scene drawn;
    drawn.add("a prop", make_prop_model(prop, plain, masked), recorded::parts);
    const auto turned = drawn.add("a turned prop", make_prop_model(prop, plain, two_sided), recorded::parts);
    turned.get<transform_component>().set_rotation_euler_global(math::vec3(30.0f, 40.0f, 0.0f));
    const auto mirrored = drawn.add("a mirrored prop", make_prop_model(prop, masked, two_sided), recorded::parts);
    mirrored.get<transform_component>().set_scale_local(math::vec3(-1.0f, 2.0f, 1.0f));
    const auto small_prop = drawn.add("a prop with levels", make_prop_model(leveled, plain, masked), recorded::parts);
    const auto uneven = drawn.add("a prop with levels and a small part", make_prop_model(leveled, plain, masked), recorded::parts);
    drawn.add("a prop with a see-through part", make_prop_model(prop, plain, see_through), recorded::parts);
    const auto mover = drawn.add("a prop that will move", make_prop_model(prop, plain, plain), recorded::parts);
    const auto bent = drawn.add("a prop one node of which will move", make_prop_model(prop, plain, plain), recorded::parts);
    const auto hidden = drawn.add("a prop with a hidden node", make_prop_model(prop, plain, plain), recorded::parts);
    const auto shadowless = drawn.add("a prop with a node that casts no shadow", make_prop_model(prop, plain, plain), recorded::parts);
    const auto recolored = drawn.add("a prop with a recolored part", make_prop_model(prop, plain, plain), recorded::parts);
    const auto reloaded_prop = drawn.add("a prop whose material reloads", make_prop_model(prop, plain, reloading), recorded::parts);
    const auto swapped = drawn.add("a prop that becomes another", make_prop_model(prop, plain, plain), recorded::parts);
    const auto biased = drawn.add("a prop with a level bias", make_prop_model(leveled, plain, plain), recorded::parts);
    auto coarse = biased.get<model_component>().get_model();
    coarse.set_lod_selection_bias(1.0f);
    biased.get<model_component>().set_model(coarse);
    drawn.walk_drawn();
    find_part_node(uneven, 0).get<transform_component>().set_scale_local(math::vec3(0.05f));
    find_part_node(hidden, 1).get<transform_component>().set_active(false);
    for(auto& entry : find_part_node(shadowless, 2).get<submesh_component>().entries)
    {
        entry.casts_shadow = false;
    }
    shadowless.get<model_component>().mark_pose_dirty();
    check(recolored.get<model_component>().set_material_instance_parameter(1, "Base Color", math::vec4(1.0f, 0.0f, 0.0f, 1.0f)), "a color");

    for(const char* when : {"changed", "at rest", "at rest longer"})
    {
        drawn.walk_drawn();
        check_draws(drawn, when);
    }
    check(drawn.find_parts(hidden)->parts.size() == 2 && drawn.find_parts(mover)->parts.size() == 3, "a hidden node has no part");
    const auto* small_parts = drawn.find_parts(small_prop);
    const auto far_view = make_view(small_prop.get<transform_component>().get_position_global() - math::vec3(0.0f, 0.0f, 250.0f));
    const model_part_view far_away(nullptr, &far_view, small_parts->lods, 0, true);
    check(far_away.pick_lod(small_parts->parts.front().bounds) > 0, "a part far away is drawn at a coarser level");

    const auto bent_node = find_part_node(bent, 1);
    for(const auto& moved : {mover, bent_node})
    {
        const auto owner = moved == mover ? mover : bent;
        const math::mat4 before = *drawn.find_parts(owner)->parts[1].world;
        moved.get<transform_component>().move_by_global(math::vec3(0.5f, 0.0f, 0.0f));
        drawn.walk_drawn();
        const auto& part = drawn.find_parts(owner)->parts[1];
        check(part.prev_world != nullptr && *part.prev_world == before && *part.world != before,
              "a moved part holds where it was and where it is");
        check_draws(drawn, "one moving");
    }
    drawn.walk_drawn();
    drawn.walk_drawn();
    check(drawn.find_parts(mover)->parts[1].prev_world == nullptr, "a prop at rest again has no matrix of the last frame");
    check_draws(drawn, "at rest again");

    const std::shared_ptr<material> reloaded = make_masked_material();
    reload_asset(reloading, reloaded);
    drawn.walk_drawn();
    check(drawn.find_parts(reloaded_prop)->materials[1].drawn == reloaded.get(), "the parts name the reloaded material");
    check_draws(drawn, "one material reloaded");

    // Edited after the walk: the parts are written again for the view that asks.
    recolored.get<model_component>().set_model(make_prop_model(prop, masked, two_sided));
    check_draws(drawn, "another material after the walk");
    swapped.get<model_component>().set_model(make_prop_model(leveled, masked, plain));
    drawn.walk_drawn();
    check_draws(drawn, "another mesh");
}

/// The parts of a model at rest are not made again, and those of a model that is gone never pass for another's.
void test_parts_are_kept_at_rest()
{
    std::printf("test_parts_are_kept_at_rest\n");
    const auto plain = publish("plain", make_standard_material({}));
    const auto shown = make_prop_model(publish("prop", make_prop(mesh_shape_kind::cube)), plain, plain);
    draw_scene drawn;
    const auto resting = drawn.add("a prop", shown, recorded::parts);
    const auto replaced = drawn.add("a prop that goes", shown, recorded::parts);
    for(int frame = 0; frame < 3; ++frame)
    {
        drawn.walk_drawn();
    }
    // A place no mesh has marks the parts: it stays while they are kept.
    constexpr uint32_t MARK = 1000;
    const_cast<model_draw_parts*>(drawn.find_parts(resting))->parts.front().submesh_index = MARK;
    drawn.walk_drawn();
    check(drawn.find_parts(resting)->parts.front().submesh_index == MARK, "a model at rest keeps its parts");
    const auto added = drawn.add("a prop added after the walk", shown, recorded::parts);
    drawn.find_parts(added);
    check(drawn.find_parts(resting)->parts.front().submesh_index == MARK, "also when another one is added after the walk");
    resting.get<transform_component>().move_by_global(math::vec3(0.5f, 0.0f, 0.0f));
    drawn.walk_drawn();
    check(drawn.find_parts(resting)->parts.front().submesh_index == 0, "a moved one gets new ones");

    // The next model takes the slot, and its pose may take the memory, of the one that went.
    const uint32_t slot = drawn.find_slot(replaced);
    scene::destroy_entity(replaced);
    drawn.cases.erase(drawn.cases.begin() + 1);
    const auto taking = drawn.add("a prop in its place", shown, recorded::parts);
    taking.get<transform_component>().set_position_global(math::vec3(-40.0f, 1.0f, 20.0f));
    check(drawn.find_slot(taking) == slot, "a new model takes the free slot");
    for(const char* when : {"new in the slot", "at rest in the slot"})
    {
        drawn.walk_drawn();
        check_draws(drawn, when);
    }
}

void test_turned_model_keeps_its_submesh_box()
{
    std::printf("test_turned_model_keeps_its_submesh_box\n");
    draw_scene drawn;
    const auto shown = make_drawn_model(publish("cube", make_shape_data(mesh_shape_kind::cube)), publish("plain", make_standard_material({})));
    const auto straight = drawn.add("a cube", shown);
    const auto turned = drawn.add("a turned cube", shown);
    turned.get<transform_component>().set_rotation_euler_global(math::vec3(30.0f, 40.0f, 0.0f));
    for(int frame = 0; frame < 3; ++frame)
    {
        drawn.walk_drawn();
        auto& records = model_render_records::get_current(*drawn.scn.registry);
        for(const auto entity : {straight, turned})
        {
            const auto& model_comp = entity.get<model_component>();
            const auto slot = drawn.find_slot(entity);
            const auto* proxies = model_comp.find_current_proxies();
            require(proxies != nullptr && proxies->get_instance_bounds(0, 0) != nullptr, "the submesh's box is measured");
            const auto& own = *proxies->get_instance_bounds(0, 0);
            const auto& whole = model_comp.get_world_bounds();
            const bool is_tighter = math::length(own.get_dimensions()) < 0.95f * math::length(whole.get_dimensions());
            const auto* draw = records.find_draw(slot);
            check(draw->has_tighter_bounds == is_tighter, "the record says when the submesh's box is the tighter one");
            math::bbox tested;
            const auto test_box = [&](const math::bbox& bounds) -> uint8_t
            {
                tested = bounds;
                return 1;
            };
            records.open(slot, 0).for_each_cast(0, 1, test_box, [](const model_draw&, uint8_t) {});
            check(is_tighter ? tested == own : !tested.is_populated(), "and its shadow is tested with that box alone");
        }
    }
    check(!drawn.find_draw(straight)->has_tighter_bounds,
          "a straight cube's box is the model's");
    check(drawn.find_draw(turned)->has_tighter_bounds,
          "a turned one's is larger than its submesh's");
}

void test_marks_reach_the_component()
{
    std::printf("test_marks_reach_the_component\n");
    draw_scene drawn;
    const auto shown = make_drawn_model(publish("cube", make_shape_data(mesh_shape_kind::cube)), publish("plain", make_standard_material({})));
    const auto walked = drawn.add("a cube", shown);
    const auto asked = drawn.add("a cube something asks before the walk", shown);
    const auto unmarked = drawn.add("a cube no view draws", shown);
    drawn.walk();
    drawn.walk();
    const uint64_t frame = gfx::get_render_frame();
    const auto get_frame = [](entt::handle entity)
    {
        return entity.get<model_component>().get_last_render_frame();
    };
    auto& records = model_render_records::get_current(*drawn.scn.registry);
    records.mark_rendered(drawn.find_slot(walked), frame);
    records.mark_rendered(drawn.find_slot(asked), frame);
    check(get_frame(walked) < frame && get_frame(asked) < frame, "a mark waits in the record");
    records.hand_over_mark(asked, asked.get<model_component>());
    check(get_frame(asked) == frame && get_frame(walked) < frame, "what asks early gets it for its own model");

    const auto added = drawn.add("a cube added after the walk", shown);
    model_render_records::find_kept(*drawn.scn.registry)->hand_over_mark(added, added.get<model_component>());
    check(added.get<model_component>().is_newly_created(), "a model without a record yet stays new");
    drawn.walk();
    check(get_frame(walked) == frame, "the next walk hands the mark over");
    check(get_frame(unmarked) < frame, "a model nothing marked stays unmarked");
}

/// An animation that only runs in view asks before the walk whether its model was drawn.
void test_animation_follows_the_mark()
{
    std::printf("test_animation_follows_the_mark\n");
    draw_scene drawn;
    const auto shown = make_drawn_model(publish("placed", make_placed_cube(1)), publish("plain", make_standard_material({})));
    const auto seen = drawn.add("a seen cube", shown);
    const auto unseen = drawn.add("an unseen cube", shown);
    for(auto entity : {seen, unseen})
    {
        entity.emplace<animation_component>().set_culling_mode(animation_component::culling_mode::renderer_based);
    }
    animation_system animations;
    for(int frame = 0; frame < 4; ++frame)
    {
        drawn.walk();
        model_render_records::get_current(*drawn.scn.registry).mark_rendered(drawn.find_slot(seen), gfx::get_render_frame());
    }
    gfx::frame();
    animations.on_frame_update(drawn.scn, frame_times{});
    check(seen.get<model_component>().was_used_last_frame(), "the animation finds that a view drew its model");
    check(!unseen.get<model_component>().was_used_last_frame(), "and that none drew the other");
}

/// A rig hands the input pose back after the walk: every model of a batch stays where the walk saw it.
void test_batch_stands_where_the_walk_saw_it()
{
    std::printf("test_batch_stands_where_the_walk_saw_it\n");
    draw_scene drawn;
    const auto plain = publish("plain", make_standard_material({}));
    const auto cube = drawn.add("a cube", make_drawn_model(publish("cube", make_shape_data(mesh_shape_kind::cube)), plain));
    const auto halved = drawn.add("a halved cube", make_drawn_model(publish("halved", make_halved(mesh_shape_kind::cube)), plain), recorded::parts);
    drawn.walk_drawn();
    auto& records = model_render_records::get_current(*drawn.scn.registry);
    for(auto entity : {cube, halved})
    {
        const math::mat4 walked = entity.get<transform_component>().get_transform_global();
        entity.get<transform_component>().move_by_global(math::vec3(0.0f, 1.0f, 0.0f));
        const math::mat4 moved = entity.get<transform_component>().get_transform_global();
        uint32_t count = 0;
        records.open(drawn.find_slot(entity), 0).for_each_drawn(0,
                               make_view(math::vec3(0.0f)),
                               [&](const model_draw& draw)
                               {
                                   ++count;
                                   check(moved != walked && *draw.world == walked, "a model is batched where the walk saw it");
                               });
        check(count > 0, "the view sees the model");
    }
}

/// model_draw::takes_clusters: not with a material that moves vertices, nor at a level of detail that settings of the model pick,
/// nor with levels that are meshes of their own.
void test_draws_tell_what_clusters_need()
{
    std::printf("test_draws_tell_what_clusters_need\n");
    draw_scene drawn;
    const auto plain = publish("plain", make_standard_material({}));
    const auto waving = publish("waving", make_waving_material());
    const auto cube = publish("clustered_cube", make_shape_data(mesh_shape_kind::cube));
    const auto prop = publish("clustered_prop", make_prop(mesh_shape_kind::cube));
    auto pinned = make_drawn_model(cube, plain);
    pinned.set_lod_override_enabled(true);
    auto biased = make_drawn_model(cube, plain);
    biased.set_lod_selection_bias(1.0f);
    auto sized = make_drawn_model(cube, plain);
    sized.set_lod_screen_sizes({1.0f, 0.1f});
    const auto sole = drawn.add("a cube", make_drawn_model(cube, plain));
    const auto parts = drawn.add("a prop", make_prop_model(prop, plain, waving), recorded::parts);
    const std::vector<entt::handle> set{drawn.add("a cube at a level of its own", pinned),
                                        drawn.add("a cube with a bias", biased),
                                        drawn.add("a cube with sizes of its own", sized)};
    auto leveled = make_drawn_model(cube, plain);
    leveled.set_lod(prop, 1);
    const auto levels = drawn.add("a cube that is another mesh from afar", leveled, recorded::parts);
    drawn.walk_drawn();
    auto& records = model_render_records::get_current(*drawn.scn.registry);
    const auto for_each_draw = [&](entt::handle entity, const auto& visit)
    {
        uint32_t count = 0;
        records.open(drawn.find_slot(entity), 0).for_each_drawn(0,
                                                                make_view(math::vec3(0.0f)),
                                                                [&](const model_draw& draw)
                                                                {
                                                                    ++count;
                                                                    visit(draw);
                                                                });
        check(count > 0, "the view sees the model");
    };
    for_each_draw(sole,
                  [&](const model_draw& draw)
                  {
                      check(draw.takes_clusters(), "a model of one submesh takes clusters, however few triangles it has");
                  });
    for_each_draw(parts,
                  [&](const model_draw& draw)
                  {
                      const bool is_second = draw.submesh_index == 1;
                      check(draw.takes_clusters() != is_second, "so does a part, unless its material moves vertices");
                  });
    for_each_draw(levels,
                  [&](const model_draw& draw)
                  {
                      check(!draw.takes_clusters(), "levels that are meshes of their own take none");
                  });
    for(auto entity : set)
    {
        for_each_draw(entity,
                      [&](const model_draw& draw)
                      {
                          check(!draw.takes_clusters(), "nor does a model whose override, bias or sizes pick its level");
                      });
    }
}

/// A model that no view draws keeps the pose it had: its boxes are not where its nodes are now.
void test_undrawn_models_are_not_culled_by_old_boxes()
{
    std::printf("test_undrawn_models_are_not_culled_by_old_boxes\n");
    const auto plain = publish("plain", make_standard_material({}));
    draw_scene drawn;
    const auto bent = drawn.add("a prop bent out of view", make_prop_model(publish("prop", make_prop(mesh_shape_kind::cube)), plain, plain), recorded::parts);
    drawn.walk_drawn();
    for(int frame = 0; frame < 4; ++frame)
    {
        drawn.walk();
    }
    find_part_node(bent, 1).get<transform_component>().move_by_global(math::vec3(0.0f, 30.0f, 0.0f));
    drawn.walk();
    check(bent.get<model_component>().find_current_proxies() == nullptr, "the boxes are not the pose's");
    check(!drawn.find_parts(bent)->has_current_bounds, "the records say so");
    check_draws(drawn, "bent");
}

/// What is still on its way when the records are written is waited for by the view that draws it.
void test_views_wait_for_what_is_loading()
{
    std::printf("test_views_wait_for_what_is_loading\n");
    std::atomic<bool> release{false};
    const auto cube = publish("cube", make_shape_data(mesh_shape_kind::cube));
    const auto far_cube = publish("far_cube", make_halved(mesh_shape_kind::cube));
    const auto plain = publish("plain", make_standard_material({}));
    const auto late = publish("late", make_standard_material({}));
    draw_scene drawn;
    auto two_assets = make_drawn_model(cube, plain);
    two_assets.set_lod(far_cube, 1);
    const auto far_late = drawn.add("a cube whose far mesh is late", two_assets, recorded::parts);
    const auto bare = drawn.add("a cube whose material is late", make_drawn_model(cube, late));
    drawn.walk_drawn();
    hold_asset(far_cube, release);
    hold_asset(late, release);
    drawn.walk_drawn();
    const auto* far_parts = drawn.find_parts(far_late);
    check(far_parts != nullptr && !far_parts->get_level(0).is_loading && far_parts->get_level(1).is_loading,
          "only the level whose mesh is late waits");
    check(drawn.find_draw(bare) == nullptr && drawn.find_parts(bare)->is_loading, "a model without its material waits");
    release.store(true);
    check_draws(drawn, "loaded late");
    drawn.walk_drawn();
    check_draws(drawn, "loaded");
}

/// How a pass draws each kind of model, for every setting of the batching.
void test_passes_pick_one_way_for_each_submesh()
{
    std::printf("test_passes_pick_one_way_for_each_submesh\n");
    for(const bool is_batching : {false, true})
    {
        for(const bool is_batching_skinned : {false, true})
        {
            const auto rigid = model_draw_ways::pick({}, false, is_batching, is_batching_skinned);
            check(rigid.batches_rigid == is_batching && !rigid.batches_skinned && rigid.draws_alone() == !is_batching,
                  "a rigid model follows the batching of static meshes");
            const auto skinned = model_draw_ways::pick({.is_skinned = true}, false, is_batching, is_batching_skinned);
            check(skinned.batches_skinned == is_batching_skinned && skinned.batches_rigid == (is_batching && is_batching_skinned) &&
                      skinned.draws_alone() == !skinned.batches_rigid,
                  "a skinned one that of skinned meshes, its rigid submeshes both");
            check(rigid.draws_batched() == is_batching && skinned.draws_batched() == is_batching_skinned,
                  "the batches take of a skinned model what they batch, also while its rigid submeshes are drawn alone");
            const auto morphed =
                model_draw_ways::pick({.is_skinned = true, .may_morph = true}, true, is_batching, is_batching_skinned);
            check(!morphed.draws_batched() && morphed.draws_alone(), "a morphed one is drawn alone");
        }
    }
}

void run_model_draw_records_suite(rtti::context& ctx)
{
    bgfx::Init init;
    init.type = bgfx::RendererType::Noop;
    if(!gfx::init(init))
    {
        check(false, "bgfx initialises on the Noop renderer");
        gfx::shutdown();
        return;
    }
    RUN_CASE(test_records_draw_what_the_components_do());
    RUN_CASE(test_parts_draw_what_the_components_do());
    RUN_CASE(test_parts_are_kept_at_rest());
    RUN_CASE(test_turned_model_keeps_its_submesh_box());
    RUN_CASE(test_marks_reach_the_component());
    RUN_CASE(test_animation_follows_the_mark());
    RUN_CASE(test_batch_stands_where_the_walk_saw_it());
    RUN_CASE(test_draws_tell_what_clusters_need());
    RUN_CASE(test_undrawn_models_are_not_culled_by_old_boxes());
    RUN_CASE(test_views_wait_for_what_is_loading());
    RUN_CASE(test_passes_pick_one_way_for_each_submesh());
    ctx.get_cached<asset_manager>().unload_all();
    gfx::shutdown();
}

} // namespace

REGISTER_TEST_SUITE("model draw records", run_model_draw_records_suite)
