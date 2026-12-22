#include "world_triangles.h"

#include <engine/assets/impl/asset_reader.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/threading/threader.h>

#include <base/hash.hpp>
#include <bx/string.h>
#include <concurrency/parallel.h>
#include <graphics/graphics.h>
#include <logging/logging.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace unravel
{
namespace
{

/// The render frames bgfx takes at most to give the memory of a destroyed buffer back: the frame that destroys it is
/// rendered after the one being built, and the GPU finishes the frames before it first.
constexpr uint32_t release_frames = 6;
/// The render frames between two tries to make buffers bgfx had no handle for.
constexpr uint32_t retry_frames = 120;
/// The updates a view holds still for before the LODs are chosen again for it, while not everything is traced at full
/// detail: a choice for each step of a moving camera would upload the scene each time.
constexpr uint32_t view_settle_updates = 20;
/// The part of the room left free when not all fits, one in this many: the memory a device may use falls a little now and
/// then, and what is traced should still fit then.
constexpr uint64_t spare_room_divisor = 8;
/// The sides of its triangles rays meet a submesh drawn with a material of culling @p cull from: the ones the culling
/// keeps, by the mesh's own winding, so a mirroring placement keeps its outside.
auto get_triangle_sides(cull_type cull) -> triangle_sides
{
    switch(cull)
    {
        case cull_type::none:
            return triangle_sides::both;
        case cull_type::clockwise:
            return triangle_sides::back;
        case cull_type::counter_clockwise:
        default:
            return triangle_sides::front;
    }
}

/// The compiled file of the mesh @p handle names; empty for a mesh without one.
auto get_compiled_mesh_file(const asset_handle<mesh>& handle) -> fs::path
{
    const std::string& key = handle.id();
    if(!fs::has_known_protocol(key))
    {
        return {};
    }
    fs::path compiled = asset_reader::resolve_compiled_path(key);
    fs::error_code ec;
    if(!fs::exists(fs::make_extended_length_path_if_long(compiled), ec))
    {
        return {};
    }
    return compiled;
}

/// The rows @p backing holds.
auto get_rows(const gfx::eviction::backing_buffer& backing) -> triangle_row*
{
    return reinterpret_cast<triangle_row*>(backing->data());
}

/// A static buffer of the rows in @p backing for compute reads; bgfx holds them until it has uploaded them.
auto create_row_buffer(const gfx::eviction::backing_buffer& backing) -> bgfx::VertexBufferHandle
{
    gfx::eviction::reclaim_for(backing->size());
    const auto buffer = gpu_resource::make_uint4_buffer(gfx::eviction::make_backing_ref(backing));
    gfx::eviction::note_pending_allocation(backing->size());
    return buffer;
}

void log_detail_loss(const world_triangles::detail_loss& loss)
{
    APPLOG_WARNING("The scene's triangles take {} at full detail, more than ray tracing may take on this GPU. Of its {} "
                   "submeshes, {} are traced at a lower level of detail and {} are left out. What is traced takes {}.",
                   bx::toHuman<32>(loss.full.get_total(), bx::Units::KibiByte, 2).getCPtr(),
                   loss.submeshes,
                   loss.simplified_submeshes,
                   loss.left_out_submeshes,
                   bx::toHuman<32>(loss.traced.get_total(), bx::Units::KibiByte, 2).getCPtr());
}

} // namespace

world_triangles::~world_triangles()
{
    cancel_reading();
    release_buffers();
}

void world_triangles::update(rtti::context& ctx, scene& scn, const layer_mask& render_mask, const math::vec3& view_position)
{
    take_opened_meshes();
    collect_submeshes(ctx, scn, render_mask);
    drop_unused_meshes();
    follow_view(view_position);
    auto& pool = *ctx.get_cached<threader>().pool;
    const triangle_budget budget = get_device_triangle_budget();
    const bool is_needed = needs_choice(budget);
    if(is_needed || may_show_better())
    {
        if(get_building_meshes() > 0)
        {
            return;
        }
        if(choose_detail(budget, is_needed))
        {
            if(is_needed)
            {
                release_buffers();
            }
            start_reading(pool);
        }
    }
    if(follow_reading(pool))
    {
        upload_instances();
    }
}

auto world_triangles::is_ready() const -> bool
{
    return has_geometry() && bgfx::isValid(instance_buffer_) && !is_choice_due_ && get_building_meshes() == 0;
}

auto world_triangles::has_geometry() const -> bool
{
    return bgfx::isValid(tree_buffer_) && bgfx::isValid(vertex_buffer_);
}

/// Lets the buffers go. The next geometry waits for their memory: a scene may take all the room there is, once.
void world_triangles::release_buffers()
{
    if(has_geometry())
    {
        upload_frame_ = gfx::get_render_frame() + release_frames;
    }
    gpu_resource::destroy_handle(tree_buffer_);
    gpu_resource::destroy_handle(vertex_buffer_);
    // Its rows say where the submeshes were.
    gpu_resource::destroy_handle(instance_buffer_);
}

auto world_triangles::get_building_meshes() const -> uint32_t
{
    return uint32_t(std::count_if(meshes_.begin(),
                                  meshes_.end(),
                                  [](const auto& item)
                                  {
                                      return item.second.job.valid();
                                  }));
}

auto world_triangles::is_reading() const -> bool
{
    return reading_.valid() && !has_geometry();
}

auto world_triangles::get_instance_count() const -> uint32_t
{
    return instance_count_;
}

auto world_triangles::get_detail_loss() const -> const detail_loss&
{
    return detail_loss_;
}

auto world_triangles::get_revision() const -> uint64_t
{
    return revision_;
}

void world_triangles::bind(uint8_t first_stage) const
{
    bgfx::setBuffer(first_stage + 0, tree_buffer_, bgfx::Access::Read);
    bgfx::setBuffer(first_stage + 1, vertex_buffer_, bgfx::Access::Read);
    bgfx::setBuffer(first_stage + 2, instance_buffer_, bgfx::Access::Read);
}

auto world_triangles::get_materials() const -> const std::vector<material::sptr>&
{
    return materials_;
}

void world_triangles::open_mesh(tpp::thread_pool& pool, mesh_entry& entry, const fs::path& compiled_file)
{
    const std::shared_ptr<mesh> source = entry.source;
    const fs::path file = compiled_file.empty() ? fs::path() : fs::path(get_traced_mesh_file(compiled_file.string()));
    // The job reads the mesh; the continuation, on this thread, holds it until the job ends and lets it go here, whenever
    // the entry goes: a mesh frees GPU buffers when its last holder releases it.
    entry.job = pool.schedule("Mesh Triangle Trees",
                              [opened_mesh = source.get(), file]()
                              {
                                  return std::make_shared<const traced_mesh>(load_or_build_traced_mesh(*opened_mesh, file));
                              })
                    .then(tpp::this_thread::get_id(),
                          [source](auto opened)
                          {
                              return opened.get();
                          })
                    .share();
}

/// Takes the meshes opened since, once none is being opened: each take reads and uploads the whole geometry again.
void world_triangles::take_opened_meshes()
{
    const auto is_unfinished = [](const auto& item)
    {
        return item.second.job.valid() && !item.second.job.is_ready();
    };
    if(std::any_of(meshes_.begin(), meshes_.end(), is_unfinished))
    {
        return;
    }
    for(auto& [key, entry] : meshes_)
    {
        if(entry.job.valid())
        {
            entry.traced = entry.job.get();
            entry.places.assign(entry.traced->submeshes.size(), {});
            entry.chosen_places = entry.places;
            entry.job = {};
            is_choice_due_ = true;
        }
    }
}

auto world_triangles::get_material_traits(const material* mat) -> material_traits
{
    material_traits traits;
    if(mat == nullptr)
    {
        return traits;
    }
    traits.sides = get_triangle_sides(mat->get_cull_type());
    if(const auto* graph = mat->safe_cast<graph_material>())
    {
        traits.mask = graph->casts_shadow() ? triangle_mask::shadow_caster : triangle_mask::shadowless;
        traits.blend = graph->get_blend_mode();
        traits.decides = graph->has_partial_coverage();
    }
    return traits;
}

auto world_triangles::get_material_slot(const material::sptr& mat) -> uint32_t
{
    const auto [found, is_new] = material_slots_.try_emplace(mat.get(), uint32_t(materials_.size()));
    if(is_new)
    {
        materials_.push_back(mat);
        material_traits_.push_back(get_material_traits(mat.get()));
    }
    return found->second;
}

void world_triangles::collect_submeshes(rtti::context& ctx, scene& scn, const layer_mask& render_mask)
{
    for(auto& [key, entry] : meshes_)
    {
        entry.is_used = false;
    }
    submeshes_.clear();
    materials_.clear();
    material_traits_.clear();
    material_slots_.clear();
    auto& pool = *ctx.get_cached<threader>().pool;
    scn.registry->view<transform_component, model_component, active_component>().each(
        [&](auto e, auto&& transform_comp, auto&& model_comp, auto&& active)
        {
            if(!model_comp.is_enabled() || !rendering::pipeline::is_on_rendered_layer(*scn.registry, e, render_mask))
            {
                return;
            }
            const model& mdl = model_comp.get_drawn_model();
            mesh_entry* entry = find_or_add_mesh(pool, mdl.get_lod(0));
            if(entry != nullptr && entry->traced != nullptr)
            {
                place_submeshes(*entry, mdl, model_comp, transform_comp.get_transform_global().get_matrix());
            }
        });
}

/// The entry of the mesh @p handle names, used by this update; it starts being opened when it is new. Null while the mesh is
/// not loaded.
auto world_triangles::find_or_add_mesh(tpp::thread_pool& pool, const asset_handle<mesh>& handle) -> mesh_entry*
{
    if(!handle.is_ready())
    {
        return nullptr;
    }
    const std::shared_ptr<mesh> source = handle.get();
    if(source == nullptr)
    {
        return nullptr;
    }
    const auto [found, is_new] = meshes_.try_emplace(source.get());
    mesh_entry& entry = found->second;
    entry.is_used = true;
    if(is_new)
    {
        entry.source = source;
        entry.arrival = arrivals_++;
        is_choice_due_ = true;
        open_mesh(pool, entry, get_compiled_mesh_file(handle));
    }
    return &entry;
}

/// Places each submesh of @p entry that rays can hit where @p component, whose model is @p mdl and stands at @p world,
/// draws it.
void world_triangles::place_submeshes(mesh_entry& entry,
                                      const model& mdl,
                                      const model_component& component,
                                      const math::mat4& world)
{
    const auto& traced = entry.traced->submeshes;
    const auto& pose = component.get_submesh_transforms();
    for(uint32_t submesh = 0; submesh < uint32_t(traced.size()); ++submesh)
    {
        const mesh::submesh* info = entry.source->get_submesh(submesh, 0);
        if(info == nullptr || traced[submesh].lods.empty())
        {
            continue;
        }
        const uint32_t slot = get_material_slot(mdl.find_loaded_render_material(info->data_group_id));
        pose.for_each_placement(submesh,
                                world,
                                [&](const math::mat4& placement)
                                {
                                    submeshes_.push_back({&entry, submesh, slot, placement});
                                });
    }
}

void world_triangles::drop_unused_meshes()
{
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        const bool is_used = it->second.is_used;
        is_choice_due_ = is_choice_due_ || !is_used;
        it = is_used ? std::next(it) : meshes_.erase(it);
    }
}

/// Counts the updates the view has held still for, up to one past those it takes to settle.
void world_triangles::follow_view(const math::vec3& view_position)
{
    still_updates_ = view_position == view_position_ ? std::min(still_updates_ + 1, view_settle_updates + 1) : 0u;
    view_position_ = view_position;
}

/// Whether the LODs are to be chosen again for @p budget: the meshes changed, what is traced no longer fits, or there is a
/// quarter more room for submeshes that gave up detail.
auto world_triangles::needs_choice(const triangle_budget& budget) const -> bool
{
    return is_choice_due_ || !budget.holds(detail_loss_.traced) ||
           (detail_loss_.has_any() && budget.total_bytes / 5 > chosen_bytes_ / 4);
}

/// Whether submeshes that gave up detail may get some back because the view moved and has just settled.
auto world_triangles::may_show_better() const -> bool
{
    return detail_loss_.has_any() && still_updates_ == view_settle_updates;
}

auto world_triangles::get_full_bytes() const -> triangle_bytes
{
    triangle_bytes full;
    for(const auto& [key, entry] : meshes_)
    {
        for(const traced_submesh& submesh : entry.traced->submeshes)
        {
            full += submesh.lods.empty() ? triangle_bytes{} : submesh.lods.front().extent.get_bytes();
        }
    }
    return full;
}

auto world_triangles::get_meshes_by_arrival() -> std::vector<mesh_entry*>
{
    std::vector<mesh_entry*> entries;
    entries.reserve(meshes_.size());
    for(auto& [key, entry] : meshes_)
    {
        entries.push_back(&entry);
    }
    std::sort(entries.begin(),
              entries.end(),
              [](const mesh_entry* a, const mesh_entry* b)
              {
                  return a->arrival < b->arrival;
              });
    return entries;
}

/// What every submesh of @p entries asks for, one mesh's submeshes after another's.
auto world_triangles::make_demands(const std::vector<mesh_entry*>& entries) const -> std::vector<detail_demand>
{
    std::vector<detail_demand> demands;
    for(mesh_entry* entry : entries)
    {
        entry->first_demand = demands.size();
        for(const traced_submesh& submesh : entry->traced->submeshes)
        {
            demands.push_back({&submesh});
        }
    }
    for(const placed_submesh& item : submeshes_)
    {
        detail_demand& demand = demands[item.source->first_demand + item.submesh];
        demand.shown_unit = std::max(demand.shown_unit, get_shown_unit(demand.submesh->bounds, item.world, view_position_));
    }
    return demands;
}

/// Chooses the LOD each submesh is traced at within @p budget. Whether that is another choice than the last one and, unless
/// it @p is_needed, one worth reading the scene again for.
auto world_triangles::choose_detail(const triangle_budget& budget, bool is_needed) -> bool
{
    const std::vector<mesh_entry*> entries = get_meshes_by_arrival();
    const std::vector<detail_demand> demands = make_demands(entries);
    triangle_budget room = budget;
    if(!budget.holds(get_full_bytes()))
    {
        room.total_bytes -= room.total_bytes / spare_room_divisor;
    }
    const std::vector<uint32_t> lods = choose_triangle_detail(demands, room, 0.0f);
    std::vector<uint32_t> last_lods;
    std::size_t hash = lods.size();
    for(const mesh_entry* entry : entries)
    {
        utils::hash_combine(hash, entry->arrival);
        for(const submesh_place& place : entry->chosen_places)
        {
            last_lods.push_back(place.lod);
        }
    }
    utils::hash_combine(hash, XXH3_64bits(lods.data(), lods.size() * sizeof(uint32_t)));
    is_choice_due_ = false;
    chosen_bytes_ = budget.total_bytes;
    if(hash == choice_hash_)
    {
        return false;
    }
    if(!is_needed && !shows_better(demands, last_lods, lods))
    {
        return false;
    }
    choice_hash_ = hash;
    take_choice(entries, lods);
    return true;
}

/// Gives every submesh of @p entries its place in the next buffers for the LODs @p lods, in the order of make_demands, and
/// counts what they gave up.
void world_triangles::take_choice(const std::vector<mesh_entry*>& entries, const std::vector<uint32_t>& lods)
{
    detail_loss_ = {};
    detail_loss_.full = get_full_bytes();
    uint32_t tree_row = 0;
    uint32_t vertex_slot = 0;
    for(mesh_entry* entry : entries)
    {
        for(size_t index = 0; index < entry->chosen_places.size(); ++index)
        {
            const auto& traced = entry->traced->submeshes[index].lods;
            submesh_place& place = entry->chosen_places[index];
            place = {lods[entry->first_demand + index], tree_row, vertex_slot};
            if(traced.empty())
            {
                continue;
            }
            ++detail_loss_.submeshes;
            if(place.lod == triangle_lod_left_out)
            {
                ++detail_loss_.left_out_submeshes;
                continue;
            }
            const traced_extent& extent = traced[place.lod].extent;
            tree_row += extent.tree_rows;
            vertex_slot += extent.vertex_slots;
            detail_loss_.simplified_submeshes += place.lod > 0 ? 1u : 0u;
            detail_loss_.traced += extent.get_bytes();
        }
    }
    if(detail_loss_.has_any())
    {
        log_detail_loss(detail_loss_);
    }
}

/// Reads @p reads, which take @p bytes, into rows of their own, unless it @p is_cancelled. From a pool thread; it spreads
/// over the background pool.
auto world_triangles::read_geometry(const std::vector<geometry_read>& reads,
                                    const triangle_bytes& bytes,
                                    const std::atomic<bool>& is_cancelled) -> geometry_rows
{
    // A buffer is never empty.
    const auto make_rows = [](uint64_t row_bytes)
    {
        return std::make_shared<std::vector<std::uint8_t>>(std::max<size_t>(size_t(row_bytes), sizeof(triangle_row)));
    };
    geometry_rows rows;
    rows.trees = make_rows(bytes.trees);
    rows.vertices = make_rows(bytes.vertices);
    std::vector<uint8_t> is_read(reads.size(), 0u);
    const poolstl::background_scope background;
    poolstl::for_each_par_if(true,
                             poolstl::iota_iter<size_t>(0),
                             poolstl::iota_iter<size_t>(reads.size()),
                             [&](size_t index)
                             {
                                 if(is_cancelled)
                                 {
                                     return;
                                 }
                                 const geometry_read& read = reads[index];
                                 const submesh_place& place = read.place;
                                 const traced_extent& extent = read.source->submeshes[read.submesh].lods[place.lod].extent;
                                 is_read[index] = read_traced_geometry(
                                     *read.source,
                                     read.submesh,
                                     place.lod,
                                     {get_rows(rows.trees) + place.tree_row, extent.tree_rows},
                                     {get_rows(rows.vertices) + size_t(place.vertex_slot) * triangle_rows::vertex,
                                      size_t(extent.vertex_slots) * triangle_rows::vertex});
                             });
    for(size_t index = 0; index < reads.size(); ++index)
    {
        if(is_read[index] == 0u)
        {
            rows.damaged.push_back(reads[index].source);
        }
    }
    return rows;
}

void world_triangles::start_reading(tpp::thread_pool& pool)
{
    std::vector<geometry_read> reads;
    for(const mesh_entry* entry : get_meshes_by_arrival())
    {
        for(uint32_t index = 0; index < uint32_t(entry->chosen_places.size()); ++index)
        {
            if(entry->chosen_places[index].lod != triangle_lod_left_out)
            {
                reads.push_back({entry->traced, index, entry->chosen_places[index]});
            }
        }
    }
    cancel_reading();
    is_reading_cancelled_ = std::make_shared<std::atomic<bool>>(false);
    reading_ = pool.schedule("Scene Triangles",
                             [reads = std::move(reads), bytes = detail_loss_.traced, is_cancelled = is_reading_cancelled_]()
                             {
                                 return read_geometry(reads, bytes, *is_cancelled);
                             })
                   .share();
}

/// Lets go of what is being read; its job ends early.
void world_triangles::cancel_reading()
{
    if(is_reading_cancelled_ != nullptr)
    {
        *is_reading_cancelled_ = true;
    }
    reading_ = {};
}

/// Puts what was chosen into the buffers once it is read and their memory is free. Whether they hold the scene: as it was
/// until then, when only the view asked for another choice.
auto world_triangles::follow_reading(tpp::thread_pool& pool) -> bool
{
    if(has_geometry())
    {
        if(!reading_.valid() || !reading_.is_ready())
        {
            return true;
        }
        release_buffers();
    }
    if(!reading_.valid())
    {
        // The buffers could not be made the last time.
        start_reading(pool);
    }
    if(!reading_.is_ready() || gfx::get_render_frame() < upload_frame_)
    {
        return false;
    }
    upload_geometry();
    return has_geometry();
}

/// Makes the geometry's buffers from what was read for them.
void world_triangles::upload_geometry()
{
    const geometry_rows rows = reading_.get();
    reading_ = {};
    if(!rows.damaged.empty())
    {
        reopen_damaged_meshes(rows);
        return;
    }
    tree_buffer_ = create_row_buffer(rows.trees);
    vertex_buffer_ = create_row_buffer(rows.vertices);
    if(!has_geometry())
    {
        APPLOG_ERROR("The buffers of the scene's triangles could not be made, so ray tracing tries again shortly.");
        gpu_resource::destroy_handle(tree_buffer_);
        gpu_resource::destroy_handle(vertex_buffer_);
        upload_frame_ = gfx::get_render_frame() + retry_frames;
        return;
    }
    for(auto& [key, entry] : meshes_)
    {
        entry.places = entry.chosen_places;
    }
}

/// Removes the files that could not be read for @p rows, and forgets their meshes: the next update opens them again.
void world_triangles::reopen_damaged_meshes(const geometry_rows& rows)
{
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        const std::shared_ptr<const traced_mesh>& traced = it->second.traced;
        if(std::find(rows.damaged.begin(), rows.damaged.end(), traced) == rows.damaged.end())
        {
            ++it;
            continue;
        }
        APPLOG_WARNING("The file {} could not be read, so the mesh it keeps for ray tracing is opened again.",
                       traced->file.generic_string());
        remove_damaged_file(*traced);
        it = meshes_.erase(it);
    }
    submeshes_.clear();
    is_choice_due_ = true;
    upload_frame_ = gfx::get_render_frame() + retry_frames;
}

/// A hash of what the instances' buffer is made from.
auto world_triangles::hash_instances() const -> std::size_t
{
    std::size_t hash = submeshes_.size();
    for(const material_traits& traits : material_traits_)
    {
        utils::hash_combine(hash, uint32_t(traits.sides));
        utils::hash_combine(hash, uint32_t(traits.mask));
        utils::hash_combine(hash, uint32_t(traits.blend));
        utils::hash_combine(hash, traits.decides);
    }
    for(const placed_submesh& item : submeshes_)
    {
        utils::hash_combine(hash, item.source->arrival);
        utils::hash_combine(hash, item.submesh);
        const submesh_place& place = item.source->places[item.submesh];
        utils::hash_combine(hash, place.lod);
        utils::hash_combine(hash, place.tree_row);
        utils::hash_combine(hash, place.vertex_slot);
        utils::hash_combine(hash, item.material_slot);
        utils::hash_combine(hash, XXH3_64bits(&item.world, sizeof(item.world)));
    }
    return hash;
}

/// The instances of the submeshes that are traced.
auto world_triangles::make_instances() const -> std::vector<triangle_instance>
{
    std::vector<triangle_instance> instances;
    instances.reserve(submeshes_.size());
    for(const placed_submesh& item : submeshes_)
    {
        const submesh_place& place = item.source->places[item.submesh];
        if(place.lod == triangle_lod_left_out)
        {
            continue;
        }
        const traced_submesh& submesh = item.source->traced->submeshes[item.submesh];
        const material_traits& traits = material_traits_[item.material_slot];
        triangle_instance& instance = instances.emplace_back();
        instance.submesh = place_triangle_submesh(submesh.lods[place.lod].extent, place.tree_row, place.vertex_slot);
        instance.material_slot = item.material_slot;
        instance.sides = traits.sides;
        instance.decides = traits.decides;
        instance.mask = traits.mask;
        instance.blend = traits.blend;
        instance.world = item.world;
        instance.bounds = math::bbox::mul(submesh.bounds, item.world);
    }
    return instances;
}

void world_triangles::upload_instances()
{
    const std::size_t hash = hash_instances();
    if(hash == instance_hash_ && bgfx::isValid(instance_buffer_))
    {
        return;
    }
    const std::vector<triangle_instance> instances = make_instances();
    gpu_resource::destroy_handle(instance_buffer_);
    const std::vector<triangle_row> rows = make_triangle_instance_rows(instances);
    instance_buffer_ = create_row_buffer(
        gfx::eviction::make_backing(rows.data(), uint32_t(rows.size() * sizeof(triangle_row))));
    instance_hash_ = hash;
    instance_count_ = uint32_t(instances.size());
    ++revision_;
}

} // namespace unravel
