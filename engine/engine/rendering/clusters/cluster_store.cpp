#include "cluster_store.h"

#include <engine/engine.h>
#include <engine/events.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_triangles.h>
#include <engine/threading/threader.h>

#include <graphics/graphics.h>
#include <logging/logging.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace unravel
{
namespace
{

/// The frames that what no view asks for is kept for.
constexpr uint32_t unused_cluster_frames = 600;
/// The frames that no draw read the indices of a mesh drawn from clusters for before they go.
constexpr uint32_t idle_index_frames = 120;
/// The frames between two looks for what is unused or idle.
constexpr uint32_t idle_check_frames = 32;
/// The most frames that meshes without room in the pool wait for others that are still being opened: making it anew uploads all.
constexpr uint32_t most_pool_wait_frames = 300;

/// The clusters of @p source, which a game shipped in @p file; none without them.
auto read_shipped_clusters(mesh& source, const fs::path& file) -> cluster_mesh
{
    if(auto shipped = read_cluster_mesh_file(file, get_mesh_triangles_fingerprint(source)))
    {
        return std::move(*shipped);
    }
    APPLOG_WARNING("The game was deployed without the clusters in {0}, so that model draws its levels of detail. Deploy a "
                   "profile that has Clusters turned on.",
                   file.generic_string());
    return {};
}

} // namespace

cluster_store::~cluster_store()
{
    *is_cancelled_ = true;
}

void cluster_store::update()
{
    const uint32_t frame = gfx::get_render_frame();
    if(frame_ == frame)
    {
        return;
    }
    frame_ = frame;
    last_shape_ = nullptr;
    last_entry_ = nullptr;
    take_opened();
    if(frame_ % idle_check_frames == 0)
    {
        release_unused();
        drop_idle_indices();
    }
    place_meshes();
}

void cluster_store::take_opened()
{
    if(opening_meshes_ == 0)
    {
        return;
    }
    for(auto& [shape, entry] : meshes_)
    {
        if(entry.job.valid() && entry.job.is_ready())
        {
            entry.stored.clusters = entry.job.get();
            entry.job = {};
            --opening_meshes_;
            has_unplaced_ = has_unplaced_ || entry.has_clusters();
            may_remake_ = true;
        }
    }
}

void cluster_store::drop_idle_indices()
{
    for(const auto& [shape, entry] : meshes_)
    {
        if(entry.place)
        {
            entry.source->drop_idle_indices(idle_index_frames);
        }
    }
}

void cluster_store::place_meshes()
{
    const bool had_meshes = pool_.get_taken_bytes() > 0;
    if(has_unplaced_)
    {
        has_unplaced_ = false;
        for(auto& [shape, entry] : meshes_)
        {
            if(entry.has_clusters() && !entry.place)
            {
                place(entry);
            }
        }
    }
    if(!has_unplaced_)
    {
        waiting_since_ = UINT32_MAX;
        if(may_remake_ && is_pool_loose(pool_.get_taken_bytes(), pool_.get_capacity_bytes()))
        {
            remake_pool(false);
        }
        return;
    }
    waiting_since_ = std::min(waiting_since_, frame_);
    if(may_remake_ && (opening_meshes_ == 0 || frame_ - waiting_since_ >= most_pool_wait_frames))
    {
        remake_pool(had_meshes);
    }
}

void cluster_store::place(mesh_entry& entry)
{
    entry.place = pool_.add(entry.stored.clusters);
    if(entry.place)
    {
        entry.stored.first_chunk = (*entry.place)[cluster_array::chunks];
    }
    has_unplaced_ = has_unplaced_ || !entry.place;
}

void cluster_store::release_unused()
{
    const auto is_unused = [this](uint32_t last_used_frame)
    {
        return frame_ - last_used_frame > unused_cluster_frames;
    };
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        const mesh_entry& entry = it->second;
        if(entry.job.valid() || !is_unused(entry.last_used_frame))
        {
            ++it;
            continue;
        }
        if(entry.place)
        {
            pool_.remove(*entry.stored.clusters, *entry.place);
            may_remake_ = true;
        }
        it = meshes_.erase(it);
    }
    while(!draw_buffers_.empty() && is_unused(draw_buffers_.back()->last_used_frame))
    {
        draw_buffers_.pop_back();
    }
    for(auto& buffers : draw_buffers_)
    {
        for(occasional_buffer* held : {&buffers->filled, &buffers->tiles})
        {
            if(bgfx::isValid(held->handle) && is_unused(held->last_used_frame))
            {
                held->release();
            }
        }
    }
}

void cluster_store::keep(const mesh* shape)
{
    if(const auto found = meshes_.find(shape); found != meshes_.end())
    {
        found->second.last_used_frame = frame_;
    }
}

auto cluster_store::find(const mesh* shape) const -> const stored_clusters*
{
    const auto found = meshes_.find(shape);
    return found != meshes_.end() && found->second.place ? &found->second.stored : nullptr;
}

void cluster_store::bind(cluster_array array, uint8_t stage) const
{
    pool_.bind(array, stage);
}

auto cluster_store::get_draw_buffers(size_t phase) -> cluster_draw_buffers&
{
    while(draw_buffers_.size() <= phase)
    {
        draw_buffers_.push_back(std::make_unique<cluster_draw_buffers>());
    }
    // The phases before it are used too, so those that are not are the last ones.
    for(size_t i = 0; i <= phase; ++i)
    {
        draw_buffers_[i]->last_used_frame = frame_;
    }
    return *draw_buffers_[phase];
}

auto cluster_store::add_mesh(const mesh& shape, const asset_handle<mesh>& handle) -> mesh_entry*
{
    const std::shared_ptr<mesh> source = handle.is_ready() ? handle.get() : nullptr;
    if(source.get() != &shape)
    {
        return nullptr;
    }
    mesh_entry& entry = meshes_[&shape];
    entry.source = source;
    const fs::path compiled_file = get_compiled_mesh_file(handle);
    if(compiled_file.empty())
    {
        // Made while the engine runs: a game could only build its clusters while it is played.
        return &entry;
    }
    const fs::path file = get_cluster_mesh_file(compiled_file.string());
    const bool is_shipped = engine::context().has<deploy>();
    ++opening_meshes_;
    entry.job = open_beside_mesh(*engine::context().get_cached<threader>().pool,
                                 "Mesh Clusters",
                                 source,
                                 [file, is_shipped, is_cancelled = is_cancelled_](mesh& opened)
                                 {
                                     if(*is_cancelled)
                                     {
                                         return cluster_mesh();
                                     }
                                     return is_shipped ? read_shipped_clusters(opened, file) : load_or_build_cluster_mesh(opened, file);
                                 });
    return &entry;
}

void cluster_store::remake_pool(bool has_spare)
{
    APP_SCOPE_PERF("Rendering/Upload Clusters");
    may_remake_ = false;
    waiting_since_ = UINT32_MAX;
    const cluster_entries most = cluster_pool::get_most_entries();
    cluster_entries needed;
    std::vector<mesh_entry*> held;
    size_t left_out = 0;
    for(auto& [shape, entry] : meshes_)
    {
        entry.place.reset();
        if(!entry.has_clusters())
        {
            continue;
        }
        const cluster_entries with_it = needed.plus(cluster_entries::of(*entry.stored.clusters));
        if(!most.holds(with_it))
        {
            ++left_out;
            continue;
        }
        needed = with_it;
        held.push_back(&entry);
    }
    if(left_out > 0)
    {
        APPLOG_WARNING("The clusters of {} of {} meshes do not fit in one buffer of this GPU, so those meshes keep their levels of detail.",
                       left_out,
                       meshes_.size());
    }
    has_unplaced_ = left_out > 0;
    pool_.remake(get_pool_capacity(needed, most, has_spare));
    for(mesh_entry* entry : held)
    {
        place(*entry);
    }
}

} // namespace unravel
