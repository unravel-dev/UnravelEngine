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
#include <graphics/eviction.h>
#include <graphics/graphics.h>
#include <logging/logging.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace unravel
{
namespace
{

/// The render frames bgfx takes at most to give the memory of a destroyed buffer back: the frame that destroys it is
/// rendered after the one being built, and the GPU finishes the frames before it first.
constexpr uint32_t release_frames = 6;
/// The render frames between two tries to make buffers bgfx had no handle for.
constexpr uint32_t retry_frames = 120;
/// The updates a view holds still for before the LODs are chosen again for it, while not every mesh is traced at full
/// detail: a choice for each step of a moving camera would upload the scene each time.
constexpr uint32_t view_settle_updates = 20;
/// The part of the room left free when not all meshes fit, one in this many: the memory a device may use falls a little
/// now and then, and what is traced should still fit then.
constexpr uint64_t spare_room_divisor = 8;
/// How close, in radii of a mesh, a view counts as: from inside a mesh it would show infinitely large.
constexpr float nearest_view_radii = 0.01f;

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

/// The compiled file of the mesh @p handle names, which its trees are kept beside; empty for a mesh without one.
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

/// How large what @p bounds hold shows from @p view_position, in powers of two, so a small step of the view changes
/// nothing.
auto get_shown_size(const math::bbox& bounds, const math::vec3& view_position) -> int
{
    const float radius = math::length(bounds.get_extents());
    if(radius <= 0.0f)
    {
        return std::numeric_limits<int>::min();
    }
    const float distance = math::length(bounds.closest_point(view_position) - view_position);
    return std::ilogb(radius / std::max(distance, radius * nearest_view_radii));
}

/// A static buffer of @p row_count rows for compute reads, filled by @p write; never empty.
template<typename Write>
auto create_row_buffer(size_t row_count, Write&& write) -> bgfx::VertexBufferHandle
{
    const size_t made = std::max(row_count, size_t(1));
    const uint32_t bytes = uint32_t(made * sizeof(triangle_row));
    gfx::eviction::reclaim_for(bytes);
    // Written where bgfx takes it from: a copy would double what a large scene takes.
    const bgfx::Memory* memory = bgfx::alloc(bytes);
    const hpp::span<triangle_row> rows(reinterpret_cast<triangle_row*>(memory->data), made);
    rows[0] = {};
    write(rows);
    const auto buffer = gpu_resource::make_uint4_buffer(memory);
    gfx::eviction::note_pending_allocation(bytes);
    return buffer;
}

void log_detail_loss(const world_triangles::detail_loss& loss)
{
    APPLOG_WARNING("The scene's triangles take {} at full detail, more than ray tracing may take on this GPU. Meshes "
                   "traced at a lower level of detail: {}. Meshes left out: {}. What is traced takes {}.",
                   bx::toHuman<32>(loss.full.get_total(), bx::Units::KibiByte, 2).getCPtr(),
                   loss.simplified_meshes,
                   loss.left_out_meshes,
                   bx::toHuman<32>(loss.traced.get_total(), bx::Units::KibiByte, 2).getCPtr());
}

} // namespace

world_triangles::~world_triangles()
{
    release_buffers();
}

void world_triangles::update(rtti::context& ctx, scene& scn, const layer_mask& render_mask, const math::vec3& view_position)
{
    take_built_meshes();
    collect_submeshes(ctx, scn, render_mask);
    drop_unused_meshes();
    follow_view(view_position);
    const triangle_budget budget = get_device_triangle_budget();
    if(needs_fitting(budget))
    {
        if(!has_needed_trees(*ctx.get_cached<threader>().pool, budget))
        {
            return;
        }
        if(choose_lods(budget))
        {
            release_buffers();
        }
    }
    if(!has_geometry())
    {
        if(gfx::get_render_frame() < upload_frame_)
        {
            return;
        }
        upload_geometry();
        if(!has_geometry())
        {
            return;
        }
    }
    upload_instances();
}

auto world_triangles::is_ready() const -> bool
{
    return has_geometry() && bgfx::isValid(instance_buffer_) && !is_fitting_due_ && get_building_meshes() == 0;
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
                                      return is_building(item.second);
                                  }));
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

void world_triangles::start_build(tpp::thread_pool& pool, mesh_entry& entry, uint32_t lod)
{
    const std::shared_ptr<mesh> source = entry.source;
    fs::path file;
    if(!entry.compiled_file.empty())
    {
        file = get_traced_mesh_file(entry.compiled_file.string(), lod);
    }
    // The job reads the mesh; the continuation, on this thread, holds it until the job ends and lets it go here, whenever
    // the entry goes: a mesh frees GPU buffers when its last holder releases it.
    entry.lods[lod].job = pool.schedule("Mesh Triangle Trees",
                                        [built_mesh = source.get(), lod, file]()
                                        {
                                            return std::make_shared<const traced_mesh>(
                                                load_or_build_traced_mesh(*built_mesh, lod, file));
                                        })
                              .then(tpp::this_thread::get_id(),
                                    [source](auto built)
                                    {
                                        return built.get();
                                    })
                              .share();
}

auto world_triangles::is_building(const mesh_entry& entry) -> bool
{
    return std::any_of(entry.lods.begin(),
                       entry.lods.end(),
                       [](const mesh_lod& lod)
                       {
                           return lod.job.valid();
                       });
}

/// Takes the trees built since, once none builds: each take uploads the whole geometry again.
void world_triangles::take_built_meshes()
{
    const auto is_unfinished = [](const mesh_lod& lod)
    {
        return lod.job.valid() && !lod.job.is_ready();
    };
    for(const auto& [key, entry] : meshes_)
    {
        if(std::any_of(entry.lods.begin(), entry.lods.end(), is_unfinished))
        {
            return;
        }
    }
    for(auto& [key, entry] : meshes_)
    {
        for(mesh_lod& lod : entry.lods)
        {
            if(lod.job.valid())
            {
                lod.built = lod.job.get();
                lod.job = {};
                is_fitting_due_ = true;
            }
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
            const mesh_entry* entry = find_or_add_mesh(pool, mdl.get_lod(0));
            if(entry != nullptr && entry->lods.front().built != nullptr)
            {
                place_submeshes(*entry, mdl, model_comp, transform_comp.get_transform_global().get_matrix());
            }
        });
}

/// The entry of the mesh @p handle names, used by this update; its trees start being built when it is new. Null while the
/// mesh is not loaded.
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
        entry.compiled_file = get_compiled_mesh_file(handle);
        entry.lods.resize(std::max(source->get_lod_count(), 1u));
        entry.arrival = arrivals_++;
        is_fitting_due_ = true;
        start_build(pool, entry, 0);
    }
    return &entry;
}

/// Places each submesh of @p entry that rays can hit where @p component, whose model is @p mdl and stands at @p world,
/// draws it.
void world_triangles::place_submeshes(const mesh_entry& entry,
                                      const model& mdl,
                                      const model_component& component,
                                      const math::mat4& world)
{
    const auto& traced = entry.lods.front().built->submeshes;
    const auto& pose = component.get_submesh_transforms();
    for(uint32_t submesh = 0; submesh < uint32_t(traced.size()); ++submesh)
    {
        const mesh::submesh* info = entry.source->get_submesh(submesh, 0);
        if(info == nullptr || traced[submesh].tree.node_children.empty())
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
        is_fitting_due_ = is_fitting_due_ || !is_used;
        it = is_used ? std::next(it) : meshes_.erase(it);
    }
}

/// Counts the updates the view has held still for, up to one past those it takes to settle.
void world_triangles::follow_view(const math::vec3& view_position)
{
    still_updates_ = view_position == view_position_ ? std::min(still_updates_ + 1, view_settle_updates + 1) : 0u;
    view_position_ = view_position;
}

/// Whether the LODs are to be chosen again for @p budget: the meshes changed, what is traced no longer fits, or meshes
/// that gave up detail may get some back, from a view that just settled or with a quarter more room.
auto world_triangles::needs_fitting(const triangle_budget& budget) const -> bool
{
    if(is_fitting_due_ || !budget.holds(detail_loss_.traced))
    {
        return true;
    }
    return detail_loss_.has_any() &&
           (still_updates_ == view_settle_updates || budget.total_bytes / 5 > fitted_bytes_ / 4);
}

/// Whether every tree a choice within @p budget needs is built: those of the first LODs and, when these do not all fit,
/// of the others, which start being built then.
auto world_triangles::has_needed_trees(tpp::thread_pool& pool, const triangle_budget& budget) -> bool
{
    if(get_building_meshes() > 0)
    {
        return false;
    }
    if(budget.holds(get_full_bytes()))
    {
        return true;
    }
    bool has_all = true;
    for(auto& [key, entry] : meshes_)
    {
        for(uint32_t lod = 1; lod < uint32_t(entry.lods.size()); ++lod)
        {
            if(entry.lods[lod].built == nullptr)
            {
                start_build(pool, entry, lod);
                has_all = false;
            }
        }
    }
    return has_all;
}

auto world_triangles::get_full_bytes() const -> triangle_bytes
{
    triangle_bytes full;
    for(const auto& [key, entry] : meshes_)
    {
        full += get_triangle_bytes(*entry.lods.front().built);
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

/// What each of @p entries asks for: the bytes of the LODs that are built, and how large it shows.
auto world_triangles::make_demands(const std::vector<mesh_entry*>& entries) const -> std::vector<triangle_demand>
{
    std::unordered_map<const mesh_entry*, int> shown_sizes;
    for(const placed_submesh& item : submeshes_)
    {
        const math::bbox bounds = item.source->lods.front().built->submeshes[item.submesh].tree.get_bounds();
        const int size = get_shown_size(math::bbox::mul(bounds, item.world), view_position_);
        int& largest = shown_sizes.try_emplace(item.source, size).first->second;
        largest = std::max(largest, size);
    }
    std::vector<triangle_demand> demands;
    demands.reserve(entries.size());
    for(const mesh_entry* entry : entries)
    {
        triangle_demand& demand = demands.emplace_back();
        for(const mesh_lod& lod : entry->lods)
        {
            if(lod.built != nullptr)
            {
                demand.lods.push_back(get_triangle_bytes(*lod.built));
            }
        }
        const auto shown = shown_sizes.find(entry);
        demand.importance = shown != shown_sizes.end() ? shown->second : std::numeric_limits<int>::min();
    }
    return demands;
}

/// Chooses the LOD each mesh is traced at within @p budget and counts what the meshes gave up. Whether the buffers hold
/// other meshes or LODs than those.
auto world_triangles::choose_lods(const triangle_budget& budget) -> bool
{
    const std::vector<mesh_entry*> entries = get_meshes_by_arrival();
    is_fitting_due_ = false;
    fitted_bytes_ = budget.total_bytes;
    detail_loss_ = {};
    detail_loss_.full = get_full_bytes();
    std::vector<uint32_t> lods(entries.size(), 0u);
    if(!budget.holds(detail_loss_.full))
    {
        triangle_budget room = budget;
        room.total_bytes -= room.total_bytes / spare_room_divisor;
        lods = choose_triangle_lods(make_demands(entries), room);
    }
    size_t traced_meshes = 0;
    bool has_changed = false;
    for(size_t index = 0; index < entries.size(); ++index)
    {
        mesh_entry& entry = *entries[index];
        const uint32_t lod = lods[index];
        has_changed = has_changed || entry.traced_lod != lod;
        entry.traced_lod = lod;
        if(lod == triangle_lod_left_out)
        {
            ++detail_loss_.left_out_meshes;
            continue;
        }
        ++traced_meshes;
        detail_loss_.simplified_meshes += lod > 0 ? 1u : 0u;
        detail_loss_.traced += get_triangle_bytes(*entry.lods[lod].built);
    }
    if(has_changed && detail_loss_.has_any())
    {
        log_detail_loss(detail_loss_);
    }
    // A mesh that left the scene leaves its place behind.
    return has_changed || traced_meshes != layout_.submeshes.size();
}

void world_triangles::upload_geometry()
{
    std::vector<const traced_mesh*> traced;
    for(mesh_entry* entry : get_meshes_by_arrival())
    {
        if(entry->traced_lod != triangle_lod_left_out)
        {
            entry->place = traced.size();
            traced.push_back(entry->lods[entry->traced_lod].built.get());
        }
    }
    layout_ = place_triangles(traced);
    tree_buffer_ = create_row_buffer(layout_.tree_rows,
                                     [&](hpp::span<triangle_row> rows)
                                     {
                                         write_triangle_trees(layout_, traced, rows);
                                     });
    vertex_buffer_ = create_row_buffer(layout_.vertex_rows,
                                       [&](hpp::span<triangle_row> rows)
                                       {
                                           write_triangle_vertices(layout_, traced, rows);
                                       });
    if(!has_geometry())
    {
        APPLOG_ERROR("The buffers of the scene's triangles could not be made, so ray tracing tries again shortly.");
        gpu_resource::destroy_handle(tree_buffer_);
        gpu_resource::destroy_handle(vertex_buffer_);
        upload_frame_ = gfx::get_render_frame() + retry_frames;
    }
}

/// A hash of what the instances' buffer is made from, beside the layout.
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
        utils::hash_combine(hash, item.material_slot);
        utils::hash_combine(hash, XXH3_64bits(&item.world, sizeof(item.world)));
    }
    return hash;
}

/// The instances of the meshes that are traced, at the LODs they are traced at.
auto world_triangles::make_instances() const -> std::vector<triangle_instance>
{
    std::vector<triangle_instance> instances;
    instances.reserve(submeshes_.size());
    for(const placed_submesh& item : submeshes_)
    {
        const mesh_entry& source = *item.source;
        if(source.traced_lod == triangle_lod_left_out)
        {
            continue;
        }
        const auto& traced = source.lods[source.traced_lod].built->submeshes;
        if(item.submesh >= traced.size() || traced[item.submesh].tree.node_children.empty())
        {
            continue;
        }
        const material_traits& traits = material_traits_[item.material_slot];
        triangle_instance& instance = instances.emplace_back();
        instance.submesh = layout_.submeshes[source.place][item.submesh];
        instance.material_slot = item.material_slot;
        instance.sides = traits.sides;
        instance.decides = traits.decides;
        instance.mask = traits.mask;
        instance.blend = traits.blend;
        instance.world = item.world;
        instance.bounds = math::bbox::mul(traced[item.submesh].tree.get_bounds(), item.world);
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
    const std::vector<triangle_row> rows = make_triangle_instance_rows(layout_, instances);
    gpu_resource::destroy_handle(instance_buffer_);
    instance_buffer_ = create_row_buffer(rows.size(),
                                         [&](hpp::span<triangle_row> out)
                                         {
                                             std::copy(rows.begin(), rows.end(), out.begin());
                                         });
    instance_hash_ = hash;
    instance_count_ = uint32_t(instances.size());
    ++revision_;
}

} // namespace unravel
