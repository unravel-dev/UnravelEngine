#include "world_triangles.h"

#include <engine/assets/impl/asset_reader.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/profiler/profiler.h>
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
#include <graphics/render_pass.h>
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

/// What a frame uploads into the pool at most, one LOD of a submesh at least.
constexpr uint64_t max_upload_bytes = uint64_t(16) * 1024 * 1024;
/// What is read and not uploaded yet at most, one LOD of a submesh at least: some frames' worth, so a frame never waits.
constexpr uint64_t max_read_ahead_bytes = 4 * max_upload_bytes;
/// What a frame moves within each buffer of the pool at most, one LOD of a submesh at least.
constexpr uint64_t max_move_bytes = max_upload_bytes;
/// The updates a view holds still for before the LODs are chosen again for it, while not everything is traced at full
/// detail: a choice for each step of a moving camera would read much of the scene each time.
constexpr uint32_t view_settle_updates = 20;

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

/// Room for @p bytes of rows.
auto make_rows(uint64_t bytes) -> gfx::eviction::backing_buffer
{
    return std::make_shared<std::vector<std::uint8_t>>(size_t(bytes));
}

/// The rows @p backing has room for.
auto get_rows(const gfx::eviction::backing_buffer& backing) -> hpp::span<triangle_row>
{
    return {reinterpret_cast<triangle_row*>(backing->data()), backing->size() / sizeof(triangle_row)};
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
    finished_reads_->is_cancelled = true;
    gpu_resource::destroy_handle(instance_buffer_);
}

void world_triangles::update(rtti::context& ctx, scene& scn, const layer_mask& render_mask, const math::vec3& view_position)
{
    APP_SCOPE_PERF("Rendering/Scene Triangles Update");
    take_opened_meshes();
    collect_submeshes(ctx, scn, render_mask);
    drop_unused_meshes();
    follow_view(view_position);
    if(get_building_meshes() == 0)
    {
        update_choice();
    }
    take_read_lods();
    start_reading(*ctx.get_cached<threader>().pool);
    // Every frame, also without a move: the times of the passes after it are told apart by their order.
    const gfx::render_pass move_pass("Scene Triangles Moves");
    move_pass.touch();
    if(!pool_.make_when_due())
    {
        return;
    }
    residency_.place_rows(max_upload_bytes,
                          [&](const triangle_place& place, const triangle_rows_backing& rows)
                          {
                              pool_.upload(place, rows);
                          });
    pool_.move(move_pass.id, residency_.close_gaps(max_move_bytes));
    if(!is_choice_due_ && !is_waiting())
    {
        upload_instances();
    }
}

/// Sees to a pool of the size the scene needs and to the LODs it is to hold, once every mesh is open.
void world_triangles::update_choice()
{
    if(is_choice_due_)
    {
        full_bytes_ = get_full_bytes();
    }
    const triangle_budget budget = get_device_triangle_budget();
    const bool is_pool_due = needs_other_pool(pool_.get_capacity(), full_bytes_, budget);
    if(is_pool_due)
    {
        pool_.resize(get_pool_size(full_bytes_, budget, pool_.get_capacity()));
        residency_.reset(pool_.get_capacity());
    }
    const bool is_needed = is_choice_due_ || is_pool_due;
    if(is_needed || may_show_better())
    {
        choose_detail(is_needed);
    }
}

auto world_triangles::is_ready() const -> bool
{
    return pool_.is_valid() && bgfx::isValid(instance_buffer_) && !is_choice_due_ && get_building_meshes() == 0 && !is_waiting();
}

/// Whether a submesh the scene shows waits for its first LOD.
auto world_triangles::is_waiting() const -> bool
{
    return !residency_.is_settled() && std::any_of(submeshes_.begin(),
                                                   submeshes_.end(),
                                                   [](const placed_submesh& item)
                                                   {
                                                       return item.source->resident->submeshes[item.submesh].is_missing();
                                                   });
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
    return get_building_meshes() == 0 && !residency_.is_settled();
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
    pool_.bind(first_stage);
    bgfx::setBuffer(first_stage + 2, instance_buffer_, bgfx::Access::Read);
}

auto world_triangles::get_materials() const -> const std::vector<material::sptr>&
{
    return materials_;
}

void world_triangles::open_mesh(tpp::thread_pool& pool, mesh_entry& entry, const fs::path& compiled_file)
{
    const std::shared_ptr<mesh> source = entry.source;
    fs::path file = compiled_file.empty() ? fs::path() : fs::path(get_traced_mesh_file(compiled_file.string()));
    if(std::find(unusable_files_.begin(), unusable_files_.end(), file) != unusable_files_.end())
    {
        file.clear();
    }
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

/// Takes the meshes opened since, once none is being opened: what is chosen for one depends on them all.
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
            entry.resident = residency_.add_mesh(entry.job.get());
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
            if(entry != nullptr && entry->resident != nullptr)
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
    const auto& traced = entry.resident->traced->submeshes;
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
        it = it->second.is_used ? std::next(it) : forget_mesh(it);
    }
}

/// Takes @p mesh out, the pool included, and returns the one after it.
auto world_triangles::forget_mesh(mesh_map::iterator mesh) -> mesh_map::iterator
{
    if(mesh->second.resident != nullptr)
    {
        residency_.remove_mesh(*mesh->second.resident);
    }
    is_choice_due_ = true;
    return meshes_.erase(mesh);
}

/// Counts the updates the view has held still for, up to one past those it takes to settle.
void world_triangles::follow_view(const math::vec3& view_position)
{
    still_updates_ = view_position == view_position_ ? std::min(still_updates_ + 1, view_settle_updates + 1) : 0u;
    view_position_ = view_position;
}

/// Whether submeshes that gave up detail may get some back because the view moved and has just settled.
auto world_triangles::may_show_better() const -> bool
{
    return chosen_loss_.has_any() && still_updates_ == view_settle_updates;
}

/// What the pool holds with every submesh at full detail.
auto world_triangles::get_full_bytes() const -> triangle_bytes
{
    triangle_bytes full;
    for(const auto& [key, entry] : meshes_)
    {
        for(const traced_submesh& submesh : entry.resident->traced->submeshes)
        {
            full += get_resident_bytes(submesh, 0);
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
        for(const traced_submesh& submesh : entry->resident->traced->submeshes)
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

/// Chooses the LOD each submesh is traced at. A choice that is not @p is_needed, for a view that settled, is taken only when it
/// shows better.
void world_triangles::choose_detail(bool is_needed)
{
    const std::vector<mesh_entry*> entries = get_meshes_by_arrival();
    const std::vector<detail_demand> demands = make_demands(entries);
    const std::vector<uint32_t> lods =
        choose_triangle_detail(demands, get_choice_room(pool_.get_capacity(), full_bytes_), 0.0f);
    std::vector<uint32_t> last_lods;
    last_lods.reserve(lods.size());
    for(const mesh_entry* entry : entries)
    {
        for(const resident_submesh& submesh : entry->resident->submeshes)
        {
            last_lods.push_back(submesh.get_wanted_lod());
        }
    }
    if(is_needed || shows_better(demands, last_lods, lods))
    {
        is_choice_due_ = false;
        take_choice(entries, lods);
    }
}

/// Has the pool hold LOD @p lods of every submesh of @p entries, in the order of make_demands, and says what they gave up.
void world_triangles::take_choice(const std::vector<mesh_entry*>& entries, const std::vector<uint32_t>& lods)
{
    for(mesh_entry* entry : entries)
    {
        for(uint32_t index = 0; index < uint32_t(entry->resident->submeshes.size()); ++index)
        {
            residency_.want(*entry->resident, index, lods[entry->first_demand + index]);
        }
    }
    const detail_loss before = std::exchange(chosen_loss_, count_loss(&resident_submesh::get_wanted_lod));
    const bool has_changed = chosen_loss_.simplified_submeshes != before.simplified_submeshes ||
                             chosen_loss_.left_out_submeshes != before.left_out_submeshes;
    if(has_changed && chosen_loss_.has_any())
    {
        log_detail_loss(chosen_loss_);
    }
}

/// What the submeshes lack at the LODs @p get_lod gives: the ones that are wanted, or the ones that are traced.
auto world_triangles::count_loss(uint32_t (resident_submesh::*get_lod)() const) const -> detail_loss
{
    detail_loss loss;
    for(const auto& [key, entry] : meshes_)
    {
        for(size_t index = 0; index < entry.resident->submeshes.size(); ++index)
        {
            const traced_submesh& traced = entry.resident->traced->submeshes[index];
            const uint32_t level = (entry.resident->submeshes[index].*get_lod)();
            if(traced.lods.empty())
            {
                continue;
            }
            ++loss.submeshes;
            loss.full += traced.lods.front().extent.get_bytes();
            if(level == triangle_lod_left_out)
            {
                ++loss.left_out_submeshes;
                continue;
            }
            loss.simplified_submeshes += level > 0 ? 1u : 0u;
            loss.traced += traced.lods[level].extent.get_bytes();
        }
    }
    return loss;
}

/// Reads @p requests into @p finished, one by one as they are done. From a pool thread; it spreads over the background pool.
void world_triangles::read_lods(finished_reads& finished, const std::vector<lod_request>& requests)
{
    const poolstl::background_scope background;
    poolstl::for_each_par_if(requests.size() > 1,
                             requests.begin(),
                             requests.end(),
                             [&](const lod_request& request)
                             {
                                 if(finished.is_cancelled)
                                 {
                                     return;
                                 }
                                 const triangle_bytes bytes = request.get_extent().get_bytes();
                                 lod_rows read{request, {make_rows(bytes.trees), make_rows(bytes.vertices)}};
                                 if(!read_traced_geometry(*request.mesh->traced,
                                                          request.submesh,
                                                          request.lod,
                                                          get_rows(read.rows.trees),
                                                          get_rows(read.rows.vertices)))
                                 {
                                     read.rows = {};
                                 }
                                 finished.items.enqueue(std::move(read));
                             });
}

/// Has the thread pool read what comes next, so that some is always ready.
void world_triangles::start_reading(tpp::thread_pool& pool)
{
    std::vector<lod_request> requests = residency_.take_requests(max_read_ahead_bytes);
    if(requests.empty())
    {
        return;
    }
    pool.schedule("Scene Triangles",
                  [finished = finished_reads_, requests = std::move(requests)]()
                  {
                      read_lods(*finished, requests);
                  });
}

void world_triangles::take_read_lods()
{
    lod_rows read;
    while(finished_reads_->items.try_dequeue(read))
    {
        const std::shared_ptr<resident_mesh> mesh = read.request.mesh;
        const bool is_damaged = read.rows.trees == nullptr;
        residency_.add_rows(std::move(read));
        if(is_damaged && !mesh->is_removed)
        {
            reopen_damaged_mesh(*mesh);
        }
    }
}

/// Forgets the mesh @p damaged, whose file no longer gives what it was opened with, and its file: the next update opens it
/// again. When that does not help either, it is built and kept in memory.
void world_triangles::reopen_damaged_mesh(const resident_mesh& damaged)
{
    APPLOG_WARNING("The file {} could not be read, so the mesh it keeps for ray tracing is opened again.",
                   damaged.traced->file.generic_string());
    const fs::path& file = damaged.traced->file;
    const bool is_first_time = std::find(damaged_files_.begin(), damaged_files_.end(), file) == damaged_files_.end();
    (is_first_time ? damaged_files_ : unusable_files_).push_back(file);
    remove_damaged_file(*damaged.traced);
    const auto found = std::find_if(meshes_.begin(),
                                    meshes_.end(),
                                    [&](const auto& item)
                                    {
                                        return item.second.resident.get() == &damaged;
                                    });
    forget_mesh(found);
    // They name the mesh.
    submeshes_.clear();
}

auto world_triangles::hash_instances() const -> instance_hashes
{
    instance_hashes hashes{submeshes_.size(), 0};
    for(const material_traits& traits : material_traits_)
    {
        utils::hash_combine(hashes.placements, uint32_t(traits.sides));
        utils::hash_combine(hashes.placements, uint32_t(traits.mask));
        utils::hash_combine(hashes.placements, uint32_t(traits.blend));
        utils::hash_combine(hashes.placements, traits.decides);
    }
    for(const placed_submesh& item : submeshes_)
    {
        const resident_submesh& submesh = item.source->resident->submeshes[item.submesh];
        utils::hash_combine(hashes.placements, item.source->arrival);
        utils::hash_combine(hashes.placements, item.submesh);
        utils::hash_combine(hashes.placements, submesh.get_traced_lod() != triangle_lod_left_out);
        utils::hash_combine(hashes.placements, item.material_slot);
        utils::hash_combine(hashes.placements, XXH3_64bits(&item.world, sizeof(item.world)));
        utils::hash_combine(hashes.places, submesh.get_traced_lod());
        utils::hash_combine(hashes.places, submesh.get_traced_place().tree_row);
        utils::hash_combine(hashes.places, submesh.get_traced_place().vertex_slot);
    }
    return hashes;
}

/// The instances of the submeshes that are traced, all but where the pool holds them (place_instances).
auto world_triangles::make_instances() const -> std::vector<triangle_instance>
{
    std::vector<triangle_instance> instances;
    instances.reserve(submeshes_.size());
    for(const placed_submesh& item : submeshes_)
    {
        const resident_mesh& mesh = *item.source->resident;
        if(mesh.submeshes[item.submesh].get_traced_lod() == triangle_lod_left_out)
        {
            continue;
        }
        const material_traits& traits = material_traits_[item.material_slot];
        triangle_instance& instance = instances.emplace_back();
        instance.material_slot = item.material_slot;
        instance.sides = traits.sides;
        instance.decides = traits.decides;
        instance.mask = traits.mask;
        instance.blend = traits.blend;
        instance.world = item.world;
        instance.bounds = math::bbox::mul(mesh.traced->submeshes[item.submesh].bounds, item.world);
    }
    return instances;
}

/// Writes where the pool holds each submesh into its instance of @p rows, which were made for the same submeshes.
void world_triangles::place_instances(std::vector<triangle_row>& rows) const
{
    uint32_t instance = 0;
    for(const placed_submesh& item : submeshes_)
    {
        const resident_mesh& mesh = *item.source->resident;
        const resident_submesh& submesh = mesh.submeshes[item.submesh];
        const uint32_t lod = submesh.get_traced_lod();
        if(lod != triangle_lod_left_out)
        {
            set_instance_submesh(rows, instance++, place_triangle_submesh(mesh.get_extent(item.submesh, lod), submesh.get_traced_place()));
        }
    }
}

void world_triangles::upload_instances()
{
    const instance_hashes hashes = hash_instances();
    const bool are_rows_current = !instance_rows_.empty() && hashes.placements == instance_hashes_.placements;
    if(are_rows_current && hashes.places == instance_hashes_.places && bgfx::isValid(instance_buffer_))
    {
        return;
    }
    if(!are_rows_current)
    {
        // The tree over the instances, whose bounds hold every LOD.
        const std::vector<triangle_instance> instances = make_instances();
        instance_rows_ = make_triangle_instance_rows(instances);
        instance_count_ = uint32_t(instances.size());
    }
    place_instances(instance_rows_);
    const auto bytes = uint32_t(instance_rows_.size() * sizeof(triangle_row));
    gpu_resource::destroy_handle(instance_buffer_);
    gfx::eviction::reclaim_for(bytes);
    instance_buffer_ = gpu_resource::make_uint4_buffer(bgfx::copy(instance_rows_.data(), bytes));
    gfx::eviction::note_pending_allocation(bytes);
    instance_hashes_ = hashes;
    detail_loss_ = count_loss(&resident_submesh::get_traced_lod);
    ++revision_;
}

} // namespace unravel
