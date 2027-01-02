#include "foliage_system.h"

#include <engine/ecs/components/basic_component.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_collision.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_interaction.h>
#include <engine/foliage/foliage_query.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/foliage/foliage_scatter.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/mesh.h>
#include <engine/physics/ecs/systems/physics_system.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/model.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/threading/threader.h>

#include <graphics/graphics.h>
#include <graphics/texture.h>
#include <logging/logging.h>

#include <algorithm>
#include <iterator>
#include <limits>
#include <thread>

namespace unravel
{

namespace
{
/// Render frames a store's GPU copy lives without a draw before it is let go.
constexpr uint32_t FOLIAGE_GPU_IDLE_FRAMES = 300;
/// Render frames a mesh's cached node transforms live without a draw.
constexpr uint32_t FOLIAGE_MESH_IDLE_FRAMES = 600;
/// Gives @p draw its type's impostor atlases, while the type draws a current impostor and all three are loaded; none
/// before that, so its plants draw the coarsest LOD until the atlases are there.
void take_foliage_impostor(foliage_type_draw& draw)
{
    draw.impostor_color.reset();
    draw.impostor_normal.reset();
    draw.impostor_subsurface.reset();
    draw.impostor_lod = FOLIAGE_NO_IMPOSTOR;
    draw.far_impostor_lod = FOLIAGE_NO_IMPOSTOR;
    if(!has_current_foliage_impostor(*draw.type, draw.mesh_ptr->get_bounds(), draw.mesh_ptr->get_canopy_normals()))
    {
        return;
    }
    const auto take = [](const asset_handle<gfx::texture>& handle) -> std::shared_ptr<gfx::texture>
    {
        auto texture = handle.try_get();
        return texture && !asset_handle<gfx::texture>::is_empty(texture) ? texture : nullptr;
    };
    auto color = take(draw.type->impostor_color);
    auto normal = take(draw.type->impostor_normal);
    auto subsurface = take(draw.type->impostor_subsurface);
    if(color && normal && subsurface)
    {
        draw.impostor_color = std::move(color);
        draw.impostor_normal = std::move(normal);
        draw.impostor_subsurface = std::move(subsurface);
    }
}

/// Jobs every ring together queues in one render frame at most: a flight over new ground fills its cells over a few
/// frames instead of crowding the thread pool.
constexpr uint32_t FOLIAGE_SCATTER_JOBS_PER_FRAME = 32;

/// Whether a material of @p materials lights by the Foliage shading model.
auto is_any_foliage_shaded(const std::vector<std::shared_ptr<material>>& materials) -> bool
{
    return std::any_of(materials.begin(),
                       materials.end(),
                       [](const std::shared_ptr<material>& mat)
                       {
                           const auto* graph = mat ? mat->safe_cast<graph_material>() : nullptr;
                           return graph != nullptr && graph->get_shading_model() == material_shading_model::foliage;
                       });
}

/// The graph material @p mat is when foliage draws it and it moves its vertices by a World Position Offset; null for
/// another, and for one of the translucency pass, which foliage does not draw.
auto get_offset_graph(const std::shared_ptr<material>& mat) -> const graph_material*
{
    const auto* graph = mat ? mat->safe_cast<graph_material>() : nullptr;
    return graph != nullptr && graph->uses_world_position_offset() && !graph->is_forward() ? graph : nullptr;
}

/// Whether a material of @p materials moves its vertices by a World Position Offset that animates.
auto has_any_animated_offset(const std::vector<std::shared_ptr<material>>& materials) -> bool
{
    return std::any_of(materials.begin(),
                       materials.end(),
                       [](const std::shared_ptr<material>& mat)
                       {
                           const auto* graph = get_offset_graph(mat);
                           return graph != nullptr && graph->is_world_position_offset_animated();
                       });
}

/// Whether a material of @p materials that foliage draws (not one of the translucency pass) casts a shadow that changes
/// every frame.
auto has_any_shadow(const std::vector<std::shared_ptr<material>>& materials, auto (graph_material::*question)() const->bool) -> bool
{
    return std::any_of(materials.begin(),
                       materials.end(),
                       [question](const std::shared_ptr<material>& mat)
                       {
                           const auto* graph = mat ? mat->safe_cast<graph_material>() : nullptr;
                           return graph != nullptr && !graph->is_forward() && (graph->*question)();
                       });
}

/// The farthest a material of @p materials moves its vertices by a World Position Offset, in metres
/// (graph_material::get_max_world_position_offset); 0 when none moves them.
auto get_largest_world_position_offset(const std::vector<std::shared_ptr<material>>& materials) -> float
{
    float largest = 0.0f;
    for(const auto& mat : materials)
    {
        const auto* graph = get_offset_graph(mat);
        const float offset = graph != nullptr ? graph->get_max_world_position_offset() : 0.0f;
        largest = std::isfinite(offset) ? std::max(largest, offset) : largest;
    }
    return largest;
}

/// Whether every type of @p types is loaded: a ring grows with its types' placement settings, so it waits for them.
auto are_types_loaded(const std::vector<foliage_type_draw>& types) -> bool
{
    return std::all_of(types.begin(),
                       types.end(),
                       [](const foliage_type_draw& draw)
                       {
                           return draw.type && !asset_handle<foliage_type>::is_empty(draw.type);
                       });
}

/// Whether a mesh of @p types is still loading, as prepare_types found them.
auto is_any_mesh_loading(const std::vector<foliage_type_draw>& types) -> bool
{
    return std::any_of(types.begin(),
                       types.end(),
                       [](const foliage_type_draw& draw)
                       {
                           return draw.is_mesh_loading;
                       });
}

/// Leaves out of @p sources the ones whose type of @p types has no mesh (still loading, failed, or not named): it draws
/// nothing, and thinning measures its mesh.
void remove_foliage_sources_without_mesh(std::vector<foliage_scatter_source>& sources, const std::vector<foliage_type_draw>& types)
{
    sources.erase(std::remove_if(sources.begin(),
                                 sources.end(),
                                 [&types](const foliage_scatter_source& source)
                                 {
                                     return source.type >= types.size() || types[source.type].mesh_ptr == nullptr;
                                 }),
                  sources.end());
}

/// The loaded type of @p types that @p handle names in @p palette (the two in the same order); null when none.
auto find_foliage_palette_type(const std::vector<asset_handle<foliage_type>>& palette,
                               const std::vector<foliage_type_draw>& types,
                               const asset_handle<foliage_type>& handle) -> const foliage_type*
{
    for(size_t t = 0; t < palette.size() && t < types.size(); ++t)
    {
        if(palette[t].uid() == handle.uid())
        {
            return types[t].type.get();
        }
    }
    return nullptr;
}

/// Whether @p a and @p b name the same types in the same order.
auto is_same_palette(const std::vector<asset_handle<foliage_type>>& a, const std::vector<asset_handle<foliage_type>>& b) -> bool
{
    return std::equal(a.begin(),
                      a.end(),
                      b.begin(),
                      b.end(),
                      [](const asset_handle<foliage_type>& x, const asset_handle<foliage_type>& y)
                      {
                          return x.uid() == y.uid();
                      });
}

/// The fingerprint of an Around Camera ring's sources: the rules (@p rules_key), the terrain's bake and layers, the
/// placement settings of the rules' @p types and the scales they grow at.
auto get_scatter_key(uint64_t rules_key,
                     const terrain_component& terrain,
                     const std::vector<foliage_type_draw>& types,
                     float density,
                     float distance,
                     float focal) -> uint64_t
{
    uint64_t key = rules_key;
    const uint64_t terrain_values[] = {terrain.get_data()->key, uint64_t(terrain.get_layers().size())};
    key = foliage_mix_key(key, terrain_values, sizeof(terrain_values));
    // The focal scale to a part in a hundred: thinning keeps the plants a view of it draws, and a zoom grows them again.
    const float scales[] = {density, distance, std::round(focal * 100.0f)};
    key = foliage_mix_key(key, scales, sizeof(scales));
    for(const auto& draw : types)
    {
        const auto& type = *draw.type;
        // The key follows the mesh's full-detail size, which thinning measures (apply_foliage_scatter_thinning).
        const float mesh_radius = draw.mesh_ptr ? math::length(draw.mesh_ptr->get_detail_bounds().get_extents()) : 0.0f;
        const float values[] = {mesh_radius,
                                type.scale_range.x,
                                type.scale_range.y,
                                type.align_to_normal,
                                type.sink,
                                type.base_radius,
                                type.max_distance,
                                float(type.random_yaw),
                                type.cull_screen_size,
                                type.thinning_screen_size,
                                type.thinning_keep,
                                float(type.use_impostor)};
        key = foliage_mix_key(key, values, sizeof(values));
    }
    return key;
}

/// The identity of @p component's entity: its id, else (an entity without one) the component itself.
auto get_scatter_owner(const foliage_component& component) -> std::pair<hpp::uuid, const void*>
{
    const auto owner = component.get_owner();
    const auto* id = owner ? owner.try_get<id_component>() : nullptr;
    if(id != nullptr && !id->id.is_nil())
    {
        return {id->id, nullptr};
    }
    return {hpp::uuid{}, &component};
}

/// The id of @p terrain's entity; nil without one.
auto get_terrain_id(const terrain_component& terrain) -> hpp::uuid
{
    const auto owner = terrain.get_owner();
    const auto* id = owner ? owner.try_get<id_component>() : nullptr;
    return id != nullptr ? id->id : hpp::uuid{};
}

} // namespace

auto lays_foliage_plants_over(const foliage_component& component) -> bool
{
    if(!component.bodies_bend_plants)
    {
        return false;
    }
    const auto bends = [](const asset_handle<foliage_type>& handle)
    {
        const auto type = handle.try_get();
        return type != nullptr && get_foliage_type_interaction(*type, type->mesh_asset.try_get().get()) > 0.0f;
    };
    const auto& rules = component.get_placement_rules();
    return std::any_of(component.get_types().begin(), component.get_types().end(), bends) ||
           std::any_of(rules.begin(),
                       rules.end(),
                       [&](const foliage_placement_rule& rule)
                       {
                           return bends(rule.type);
                       });
}

namespace
{

/// Whether bodies bend the plants of @p registry: the game runs (@p physics), the plants stand up again after
/// (@p recovery), and a loaded type of one of its active Foliage components lays its plants over.
auto can_bodies_bend_plants(const physics_backend* physics, float recovery, entt::registry& registry) -> bool
{
    if(physics == nullptr || !(recovery > 0.0f))
    {
        return false;
    }
    auto view = registry.view<foliage_component, active_component>();
    return std::any_of(view.begin(),
                       view.end(),
                       [&](entt::entity entity)
                       {
                           return lays_foliage_plants_over(view.get<foliage_component>(entity));
                       });
}

/// Where the active cameras of @p registry are, into @p eyes.
void gather_interaction_eyes(entt::registry& registry, std::vector<math::vec3>& eyes)
{
    eyes.clear();
    for(const auto entity : registry.view<camera_component, active_component>())
    {
        eyes.push_back(registry.get<camera_component>(entity).get_camera().get_position());
    }
}

} // namespace

foliage_system::foliage_system()
    : colliders_(std::make_unique<foliage_colliders>())
    , interactors_(std::make_unique<foliage_interactors>())
{
}
foliage_system::~foliage_system() = default;

auto foliage_system::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    auto& ev = ctx.get_cached<events>();
    // After the physics makes its world at 10; before it tears the world down at -10.
    ev.on_play_begin.connect(sentinel_, 5, this, &foliage_system::on_play_begin);
    ev.on_play_end.connect(sentinel_, -5, this, &foliage_system::on_play_end);
    return true;
}

void foliage_system::on_play_begin(rtti::context& /*ctx*/)
{
    colliders_->reset();
    interactors_->reset();
    interaction_time_ = 0.0;
}

void foliage_system::on_play_end(rtti::context& /*ctx*/)
{
    colliders_->reset();
    interactors_->reset();
    interaction_time_ = 0.0;
}

void foliage_system::on_destroy_component(entt::registry& r, entt::entity e)
{
    auto& ctx = engine::context();
    if(!ctx.has<foliage_system>() || !ctx.has<ecs>() || !ctx.get_cached<ecs>().is_main_registry(r))
    {
        return;
    }
    // Paused or running, the physics world holds the colliders until play ends.
    auto* physics = ctx.has<physics_system>() ? ctx.get_cached<physics_system>().get_backend() : nullptr;
    ctx.get_cached<foliage_system>().colliders_->remove(entt::handle(r, e), physics);
}

auto foliage_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    // The GPU copies hold raw bgfx handles: they go before the renderer does.
    gpu_stores_.clear();
    kept_counts_.clear();
    for(auto& [key, entry] : scatter_)
    {
        retire(std::move(entry.ring));
    }
    scatter_.clear();
    // Shutting down: the rings' last jobs (a few milliseconds each) hand back the terrains they read before the rings
    // go, so no terrain is let go on a worker.
    for(const auto& ring : retired_rings_)
    {
        while(!ring->is_idle())
        {
            std::this_thread::yield();
        }
    }
    retired_rings_.clear();
    meshes_.clear();
    colliders_->reset();
    return true;
}

void foliage_system::on_frame_update(scene& scn, const frame_times& times)
{
    auto& registry = *scn.registry;
    auto view = registry.view<foliage_component>();
    if(view.begin() == view.end())
    {
        // A main scene without plants keeps no trails for the ones a later scene brings.
        if(&scn == &engine::context().get_cached<ecs>().get_scene())
        {
            interactors_->reset();
        }
        return;
    }
    for(const auto entity : view)
    {
        const auto& component = view.get<foliage_component>(entity);
        // try_get starts the load of a handle a scene registered deferred.
        (void)component.get_store().try_get();
        for(const auto& type_handle : component.get_types())
        {
            if(const auto type = type_handle.try_get())
            {
                (void)type->mesh_asset.try_get();
            }
        }
        for(const auto& rule : component.get_placement_rules())
        {
            if(const auto type = rule.type.try_get())
            {
                (void)type->mesh_asset.try_get();
            }
        }
    }
    auto& ctx = engine::context();
    if(&scn != &ctx.get_cached<ecs>().get_scene())
    {
        return;
    }
    auto* physics = physics_system::find_running_backend(ctx);
    if(physics != nullptr)
    {
        APP_SCOPE_PERF("Foliage/Colliders");
        colliders_->update(scn, *physics, project_density_, times.scaled.count());
    }
    // The bodies bend the plants of the types they lay over while the game runs, on its time: a paused game holds them
    // as they are. When there are more bodies than it takes, the ones nearest the cameras bend them.
    if(can_bodies_bend_plants(physics, project_interaction_recovery_, registry))
    {
        APP_SCOPE_PERF("Foliage/Interaction");
        interaction_time_ += double(times.scaled.count());
        gather_interaction_eyes(registry, interaction_eyes_);
        interactors_->update(registry, interaction_eyes_, interaction_time_, project_interaction_recovery_);
    }
    else
    {
        interactors_->reset();
    }
}

auto foliage_system::get_interaction() const -> const foliage_interaction&
{
    return interactors_->get_interaction();
}

auto foliage_system::get_mesh_entry(const std::shared_ptr<mesh>& mesh_ptr) -> mesh_cache_entry&
{
    auto& entry = meshes_[mesh_ptr.get()];
    if(entry.mesh_ptr.lock() != mesh_ptr)
    {
        entry = {};
        entry.mesh_ptr = mesh_ptr;
        const uint32_t lod_count = std::max(mesh_ptr->get_lod_count(), 1u);
        entry.node_transforms.resize(lod_count);
        for(uint32_t lod = 0; lod < lod_count; ++lod)
        {
            for(const auto& node : mesh_ptr->get_submesh_node_transforms(lod))
            {
                entry.node_transforms[lod].push_back(node.get_matrix());
            }
        }
        entry.imported_materials = mesh_ptr->get_imported_materials();
    }
    entry.used_frame = gfx::get_render_frame();
    return entry;
}

auto foliage_system::prepare(const foliage_component& component,
                             foliage_draw_source source,
                             const void* view,
                             const math::vec3& eye,
                             float focal,
                             math::mat4& world,
                             foliage_select_input& input,
                             std::vector<foliage_type_draw>& types,
                             foliage_gpu_store*& gpu) -> bool
{
    if(source == foliage_draw_source::around_camera)
    {
        return prepare_around_camera(component, view, eye, focal, world, input, types, gpu);
    }
    return prepare_store(component, world, input, types, gpu);
}

auto foliage_system::prepare_store(const foliage_component& component,
                                   math::mat4& world,
                                   foliage_select_input& input,
                                   std::vector<foliage_type_draw>& types,
                                   foliage_gpu_store*& gpu) -> bool
{
    world = get_foliage_component_world(component);
    gpu = nullptr;
    types.clear();
    input.types.clear();
    const auto& store_handle = component.get_store();
    if(!store_handle)
    {
        return false;
    }
    auto store = find_store(store_handle);
    if(!store)
    {
        return false;
    }
    auto& entry = gpu_stores_[store_handle.uid()];
    if(!entry)
    {
        entry = std::make_unique<foliage_gpu_store>();
    }
    entry->sync(*store);
    entry->last_used_frame = gfx::get_render_frame();
    entry->held_store = store;
    gpu = entry.get();

    input.store = store.get();
    input.cells = &gpu->get_cell_infos();
    input.cell_first = &gpu->get_cell_firsts();
    return prepare_component_input(component, input, types);
}

auto foliage_system::prepare_component_input(const foliage_component& component,
                                             foliage_select_input& input,
                                             std::vector<foliage_type_draw>& types) -> bool
{
    input.world = get_foliage_component_world(component);
    input.density = get_drawn_density(component);
    input.distance_scale = component.get_distance_scale() * project_distance_;
    input.hidden = component.get_hidden_instances().empty() ? nullptr : &component.get_hidden_instances();
    input.interaction = nullptr;
    return prepare_types(component.get_types(), component.casts_shadows, input, types);
}

auto foliage_system::prepare_select_input(const foliage_component& component,
                                          foliage_select_input& input,
                                          std::vector<foliage_type_draw>& types) -> bool
{
    return prepare_component_input(component, input, types);
}

auto foliage_system::get_scatter_job_budget() -> uint32_t&
{
    const uint32_t frame = gfx::get_render_frame();
    if(frame != scatter_budget_frame_)
    {
        scatter_budget_frame_ = frame;
        scatter_job_budget_ = FOLIAGE_SCATTER_JOBS_PER_FRAME;
    }
    return scatter_job_budget_;
}

auto foliage_system::get_scatter_entry(const foliage_component& component, const void* view, const math::vec3& eye) -> scatter_entry&
{
    const auto owner = get_scatter_owner(component);
    const scatter_key key{owner.first, owner.second, view};
    const auto found = scatter_.find(key);
    if(found != scatter_.end())
    {
        return found->second;
    }
    // A view new to this component takes the ring of the same entity that no view drew this frame (a scene reload
    // makes the component and the camera's pipeline anew), the one nearest its camera, so its cells are kept.
    const uint32_t frame = gfx::get_render_frame();
    auto adopted = scatter_.end();
    float nearest = std::numeric_limits<float>::max();
    for(auto it = scatter_.begin(); it != scatter_.end(); ++it)
    {
        const bool is_free = it->first.owner == key.owner && it->first.component == key.component && it->second.used_frame != frame &&
                             it->second.ring;
        const float distance = is_free ? math::distance(it->second.ring->get_eye(), eye) : nearest;
        if(is_free && distance < nearest)
        {
            nearest = distance;
            adopted = it;
        }
    }
    if(adopted != scatter_.end())
    {
        auto entry = std::move(adopted->second);
        scatter_.erase(adopted);
        return scatter_[key] = std::move(entry);
    }
    auto& entry = scatter_[key];
    entry.ring = std::make_unique<foliage_scatter_ring>();
    entry.gpu = std::make_unique<foliage_gpu_store>();
    return entry;
}

void foliage_system::refresh_scatter_sources(scatter_entry& entry,
                                            const foliage_component& component,
                                            const terrain_component& terrain,
                                            const std::vector<foliage_type_draw>& types,
                                            const foliage_select_input& input,
                                            float density,
                                            float distance,
                                            float focal)
{
    const uint64_t key = get_scatter_key(entry.rules_key, terrain, types, density, distance, focal);
    if(key == entry.key && entry.sources)
    {
        return;
    }
    const auto resolve = [&](const asset_handle<foliage_type>& handle)
    {
        return find_foliage_palette_type(entry.palette, types, handle);
    };
    auto sources = make_foliage_ring_sources(component.get_placement_rules(), resolve, entry.palette, terrain.get_layers().size(), distance);
    remove_foliage_sources_without_mesh(sources, types);
    apply_foliage_scatter_thinning(sources, input.types, focal, distance);
    entry.sources = std::make_shared<const std::vector<foliage_scatter_source>>(std::move(sources));
    // Past the most plants a ring holds, the rules grow thinner, keeping a part of their plants.
    const double estimate = estimate_foliage_ring_count(*terrain.get_data(), *entry.sources);
    entry.density = estimate > FOLIAGE_MAX_RING_PLANTS ? density * float(FOLIAGE_MAX_RING_PLANTS / estimate) : density;
    entry.key = key;
}

void foliage_system::retire(std::unique_ptr<foliage_scatter_ring> ring)
{
    if(ring)
    {
        retired_rings_.push_back(std::move(ring));
    }
}

auto foliage_system::prepare_around_camera(const foliage_component& component,
                                           const void* view,
                                           const math::vec3& eye,
                                           float focal,
                                           math::mat4& world,
                                           foliage_select_input& input,
                                           std::vector<foliage_type_draw>& types,
                                           foliage_gpu_store*& gpu) -> bool
{
    gpu = nullptr;
    types.clear();
    input.types.clear();
    if(!component.has_placement_rules(foliage_placement_mode::around_camera))
    {
        return false;
    }
    const auto* terrain = find_foliage_terrain(component);
    if(terrain == nullptr || !terrain->get_data())
    {
        return false;
    }
    const math::vec3 local = terrain->to_terrain_space(eye);
    auto& entry = get_scatter_entry(component, view, local);
    const uint64_t rules_key = component.get_placement_key();
    if(entry.rules_key != rules_key || entry.palette.empty())
    {
        // Another palette renumbers the types: the cells made with the old one go, or they would draw as other types.
        auto palette = make_foliage_scatter_palette(component.get_placement_rules(), foliage_placement_mode::around_camera);
        if(!is_same_palette(palette, entry.palette))
        {
            entry.ring->reset();
            entry.sources.reset();
            entry.palette = std::move(palette);
        }
        entry.rules_key = rules_key;
    }
    // Another terrain under the rules: its plants stand elsewhere.
    const auto terrain_id = get_terrain_id(*terrain);
    if(terrain_id != entry.terrain_id)
    {
        entry.ring->reset();
        entry.sources.reset();
        entry.terrain_id = terrain_id;
    }
    const bool any_drawn = prepare_types(entry.palette, component.casts_shadows, input, types);

    // The density thins the plants where they grow (a lower one keeps exactly a part of them), the distance where they
    // reach and where they draw.
    const float density = get_drawn_density(component);
    const float distance = component.get_distance_scale() * project_distance_;
    const uint32_t frame = gfx::get_render_frame();
    entry.used_frame = frame;
    // Once a render frame, whichever of the view's runs asks first (its shadows and its view share the ring), and once
    // every type has loaded: plants grown with a loading type's defaults would jump when it arrives.
    if(entry.updated_frame != frame && are_types_loaded(types))
    {
        entry.updated_frame = frame;
        // Thinning measures the meshes. A ring without sources (new, or emptied by another palette or terrain) gets them
        // at once for the types whose meshes are there, and a late mesh joins when it arrives (its size is in the key).
        // A ring with sources keeps them while a mesh reloads, and they are made again once it is back, only if that
        // changed them.
        if(!entry.sources || !is_any_mesh_loading(types))
        {
            refresh_scatter_sources(entry, component, *terrain, types, input, density, distance, focal);
        }
        auto& pool = *engine::context().get_cached<threader>().pool;
        entry.ring->update(terrain->get_data(), entry.sources, entry.key, entry.density, local, get_scatter_job_budget(), pool);
    }
    const auto& store = entry.ring->get_store();
    entry.gpu->sync(*store);
    entry.gpu->last_used_frame = frame;
    entry.gpu->held_store = store;
    gpu = entry.gpu.get();

    world = terrain->get_terrain_to_world();
    input.store = store.get();
    input.cells = &gpu->get_cell_infos();
    input.cell_first = &gpu->get_cell_firsts();
    input.world = world;
    input.density = 1.0f;
    input.distance_scale = distance;
    input.hidden = nullptr;
    input.interaction = nullptr;
    return any_drawn && store->get_instance_count() > 0;
}

auto foliage_system::prepare_types(const std::vector<asset_handle<foliage_type>>& palette,
                                   bool casts_shadows,
                                   foliage_select_input& input,
                                   std::vector<foliage_type_draw>& types) -> bool
{
    bool any_drawn = false;
    types.resize(palette.size());
    input.types.resize(palette.size());
    for(size_t t = 0; t < palette.size(); ++t)
    {
        auto& draw = types[t];
        auto& select = input.types[t];
        draw.type = palette[t].try_get();
        if(!draw.type || asset_handle<foliage_type>::is_empty(draw.type))
        {
            continue;
        }
        draw.mesh_ptr = draw.type->mesh_asset.try_get();
        // A mesh still loading reads null; a failed one, the empty mesh; a handle without a load never loads.
        draw.is_mesh_loading = !draw.mesh_ptr && draw.type->mesh_asset.is_valid();
        if(!draw.mesh_ptr || asset_handle<mesh>::is_empty(draw.mesh_ptr))
        {
            draw.mesh_ptr.reset();
            continue;
        }
        auto& mesh_entry = get_mesh_entry(draw.mesh_ptr);
        draw.node_transforms = &mesh_entry.node_transforms;
        const size_t slots = draw.mesh_ptr->get_data_groups_count();
        draw.materials.assign(slots, nullptr);
        for(size_t slot = 0; slot < slots; ++slot)
        {
            auto mat = get_foliage_slot_material(*draw.type, mesh_entry.imported_materials, slot).try_get();
            if(mat && !asset_handle<material>::is_empty(mat))
            {
                draw.materials[slot] = mat;
            }
        }
        draw.is_foliage_shaded = is_any_foliage_shaded(draw.materials);
        draw.has_animated_offset = has_any_animated_offset(draw.materials);
        draw.has_animated_shadow = has_any_shadow(draw.materials, &graph_material::is_shadow_animated);
        draw.has_unbounded_shadow = has_any_shadow(draw.materials, &graph_material::has_unbounded_shadow);
        // Its size on screen and its height are the full-detail level's; culling holds every level.
        const auto& detail = draw.mesh_ptr->get_detail_bounds();
        take_foliage_impostor(draw);
        const bool with_impostor = draw.impostor_color != nullptr;
        select.is_drawn = true;
        select.lods.prepare(*draw.type,
                            std::min(draw.mesh_ptr->get_lod_count(), FOLIAGE_MAX_LODS),
                            with_impostor,
                            get_foliage_lod_unseen_sizes(*draw.type, *draw.mesh_ptr, mesh_entry.imported_materials));
        draw.impostor_lod = with_impostor ? select.lods.impostor_lod : FOLIAGE_NO_IMPOSTOR;
        const bool with_far_impostor = with_impostor && select.lods.far_impostor_lod < select.lods.lod_count;
        draw.far_impostor_lod = with_far_impostor ? select.lods.far_impostor_lod : FOLIAGE_NO_IMPOSTOR;
        select.set_bounds(detail, draw.mesh_ptr->get_bounds());
        select.max_distance = draw.type->max_distance;
        select.casts_shadows = draw.type->casts_shadows && casts_shadows;
        select.shadow_distance = draw.type->shadow_distance;
        draw.wind = get_foliage_type_wind(*draw.type);
        draw.branches = get_foliage_type_branches(*draw.mesh_ptr);
        draw.sway = get_foliage_type_sway(*draw.type, draw.branches, draw.mesh_ptr.get());
        draw.shape = get_foliage_type_shape(detail);
        draw.base_light = get_foliage_type_base_light(*draw.type);
        draw.canopy = get_foliage_type_canopy(*draw.type, draw.mesh_ptr->get_canopy_bounds());
        select.sway_margin = 0.0f;
        select.offset_margin = get_largest_world_position_offset(draw.materials);
        any_drawn = true;
    }
    return any_drawn;
}

auto foliage_system::get_drawn_density(const foliage_component& component) const -> float
{
    return foliage_resolve_density(component.get_density_scale() * project_density_);
}

void foliage_system::set_project_settings(float density,
                                          float distance,
                                          float shadow_wind_distance,
                                          float interaction_recovery)
{
    project_shadow_wind_distance_ = std::isfinite(shadow_wind_distance) ? std::clamp(shadow_wind_distance, 0.0f, 100.0f) : 0.0f;
    project_interaction_recovery_ =
        std::isfinite(interaction_recovery) ? std::clamp(interaction_recovery, 0.0f, 10.0f) : 0.0f;
    project_density_ = foliage_resolve_density(density);
    project_distance_ = std::isfinite(distance) ? std::max(distance, 0.0f) : 1.0f;
}

void foliage_system::release_idle()
{
    const uint32_t frame = gfx::get_render_frame();
    if(frame == released_frame_)
    {
        return;
    }
    released_frame_ = frame;
    for(auto it = gpu_stores_.begin(); it != gpu_stores_.end();)
    {
        if(frame - it->second->last_used_frame > FOLIAGE_GPU_IDLE_FRAMES)
        {
            it = gpu_stores_.erase(it);
        }
        else
        {
            ++it;
        }
    }
    for(auto it = kept_counts_.begin(); it != kept_counts_.end();)
    {
        it = it->second.store.expired() ? kept_counts_.erase(it) : std::next(it);
    }
    for(auto it = scatter_.begin(); it != scatter_.end();)
    {
        if(frame - it->second.used_frame > FOLIAGE_GPU_IDLE_FRAMES)
        {
            retire(std::move(it->second.ring));
            it = scatter_.erase(it);
        }
        else
        {
            ++it;
        }
    }
    retired_rings_.erase(std::remove_if(retired_rings_.begin(),
                                        retired_rings_.end(),
                                        [](const std::unique_ptr<foliage_scatter_ring>& ring)
                                        {
                                            return ring->is_idle();
                                        }),
                         retired_rings_.end());
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        if(it->second.mesh_ptr.expired() || frame - it->second.used_frame > FOLIAGE_MESH_IDLE_FRAMES)
        {
            it = meshes_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

auto foliage_system::find_store(const asset_handle<foliage_store>& handle) const -> std::shared_ptr<const foliage_store>
{
    if(!handle)
    {
        return {};
    }
    auto store = handle.try_get();
    if(store && !asset_handle<foliage_store>::is_empty(store))
    {
        return store;
    }
    const auto found = gpu_stores_.find(handle.uid());
    return found != gpu_stores_.end() ? found->second->held_store : nullptr;
}

auto foliage_system::get_kept_instance_count(const asset_handle<foliage_store>& handle) -> size_t
{
    const auto store = find_store(handle);
    if(!store)
    {
        return 0;
    }
    auto& kept = kept_counts_[handle.uid()];
    if(kept.store.lock() != store || kept.revision != store->get_revision() || kept.density != project_density_)
    {
        kept = {store, store->get_revision(), project_density_, store->count_kept_instances(project_density_)};
    }
    return kept.count;
}

auto foliage_system::find_gpu_store(const hpp::uuid& uid) const -> const foliage_gpu_store*
{
    const auto found = gpu_stores_.find(uid);
    return found != gpu_stores_.end() ? found->second.get() : nullptr;
}

} // namespace unravel
