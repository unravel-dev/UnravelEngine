#include "cluster_store.h"

#include <engine/engine.h>
#include <engine/events.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_triangles.h>
#include <engine/threading/threader.h>

#include <graphics/eviction.h>
#include <graphics/graphics.h>
#include <logging/logging.h>

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace unravel
{
namespace
{

/// The frames that what no view asks for is kept for.
constexpr uint32_t unused_cluster_frames = 600;
/// The most frames that meshes which are there wait for others that are still being opened: every upload copies all of them.
constexpr uint32_t most_upload_wait_frames = 300;

/// The bytes that @p clusters take in the buffers.
auto get_stored_bytes(const cluster_mesh& clusters) -> uint64_t
{
    return clusters.clusters.size() * sizeof(cluster_record) + clusters.chunks.size() * sizeof(cluster_chunk) +
           clusters.groups.size() * sizeof(cluster_group_record) + clusters.words.size() * sizeof(uint32_t);
}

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
    destroy_buffers();
}

void cluster_store::destroy_buffers()
{
    gpu_resource::destroy_handle(clusters_);
    gpu_resource::destroy_handle(chunks_);
    gpu_resource::destroy_handle(groups_);
    gpu_resource::destroy_handle(words_);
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
    for(auto& [shape, entry] : meshes_)
    {
        if(entry.job.valid() && entry.job.is_ready())
        {
            entry.stored.clusters = entry.job.get();
            entry.job = {};
            if(!entry.stored.clusters->clusters.empty())
            {
                mark_outdated();
            }
        }
    }
    release_unused();
    if(is_upload_due())
    {
        upload_meshes();
        is_outdated_ = false;
    }
}

void cluster_store::mark_outdated()
{
    if(!is_outdated_)
    {
        is_outdated_ = true;
        outdated_since_ = frame_;
    }
}

auto cluster_store::is_upload_due() const -> bool
{
    return is_outdated_ && (get_opening_meshes() == 0 || frame_ - outdated_since_ >= most_upload_wait_frames);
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
        unused_bytes_ += entry.is_uploaded ? get_stored_bytes(*entry.stored.clusters) : 0;
        it = meshes_.erase(it);
    }
    // What the buffers hold of a mesh that is gone stays until they are made anew: when it is most of them, or a mesh was left
    // out for want of room.
    if(unused_bytes_ * 2 > uploaded_bytes_ || (is_over_capacity_ && unused_bytes_ > 0))
    {
        mark_outdated();
    }
    while(!draw_buffers_.empty() && is_unused(draw_buffers_.back()->last_used_frame))
    {
        draw_buffers_.pop_back();
    }
    for(auto& buffers : draw_buffers_)
    {
        if(bgfx::isValid(buffers->triangles) && is_unused(buffers->last_triangles_frame))
        {
            buffers->release_triangles();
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

auto cluster_store::find(const mesh& shape) const -> const stored_clusters*
{
    const auto found = meshes_.find(&shape);
    return found != meshes_.end() && found->second.is_uploaded ? &found->second.stored : nullptr;
}

auto cluster_store::get_opening_meshes() const -> uint32_t
{
    return uint32_t(std::count_if(meshes_.begin(),
                                  meshes_.end(),
                                  [](const auto& item)
                                  {
                                      return item.second.job.valid();
                                  }));
}

void cluster_store::bind_clusters(uint8_t stage) const
{
    bgfx::setBuffer(stage, clusters_, bgfx::Access::Read);
}

void cluster_store::bind_chunks(uint8_t stage) const
{
    bgfx::setBuffer(stage, chunks_, bgfx::Access::Read);
}

void cluster_store::bind_groups(uint8_t stage) const
{
    bgfx::setBuffer(stage, groups_, bgfx::Access::Read);
}

void cluster_store::bind_words(uint8_t stage) const
{
    bgfx::setBuffer(stage, words_, bgfx::Access::Read);
}

auto cluster_store::get_draw_buffers(size_t phase, bool with_triangles) -> cluster_draw_buffers&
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
    cluster_draw_buffers& buffers = *draw_buffers_[phase];
    if(with_triangles)
    {
        buffers.last_triangles_frame = frame_;
    }
    return buffers;
}

auto cluster_store::add_mesh(const mesh& shape, const asset_handle<mesh>& handle) -> mesh_entry*
{
    const std::shared_ptr<mesh> source = handle.is_ready() ? handle.get() : nullptr;
    if(source.get() != &shape)
    {
        return nullptr;
    }
    const fs::path compiled_file = get_compiled_mesh_file(handle);
    const fs::path file = compiled_file.empty() ? fs::path() : fs::path(get_cluster_mesh_file(compiled_file.string()));
    const bool is_shipped = !file.empty() && engine::context().has<deploy>();
    mesh_entry& entry = meshes_[&shape];
    entry.source = source;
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

void cluster_store::upload_meshes()
{
    APP_SCOPE_PERF("Rendering/Upload Clusters");
    destroy_buffers();
    const uint64_t most_bytes = std::min<uint64_t>(gpu_resource::get_max_uint4_buffer_bytes(), std::numeric_limits<uint32_t>::max());
    const uint64_t most_word_bytes = std::min(most_bytes, gpu_resource::get_max_buffer_bytes(sizeof(uint32_t)));
    uint64_t cluster_bytes = 0;
    uint64_t chunk_bytes = 0;
    uint64_t group_bytes = 0;
    uint64_t word_bytes = 0;
    std::vector<mesh_entry*> held;
    size_t left_out = 0;
    bool has_added = false;
    for(auto& [shape, entry] : meshes_)
    {
        // Still being opened: its place comes with a later upload.
        if(entry.stored.clusters == nullptr)
        {
            continue;
        }
        const cluster_mesh& clusters = *entry.stored.clusters;
        const uint64_t clusters_after = cluster_bytes + clusters.clusters.size() * sizeof(cluster_record);
        const uint64_t chunks_after = chunk_bytes + clusters.chunks.size() * sizeof(cluster_chunk);
        const uint64_t groups_after = group_bytes + clusters.groups.size() * sizeof(cluster_group_record);
        const uint64_t words_after = word_bytes + clusters.words.size() * sizeof(uint32_t);
        const bool was_uploaded = std::exchange(entry.is_uploaded, false);
        entry.is_uploaded = !clusters.clusters.empty() && clusters_after <= most_bytes && chunks_after <= most_bytes &&
                            groups_after <= most_bytes && words_after <= most_word_bytes;
        if(entry.is_uploaded)
        {
            held.push_back(&entry);
            has_added = has_added || !was_uploaded;
            cluster_bytes = clusters_after;
            chunk_bytes = chunks_after;
            group_bytes = groups_after;
            word_bytes = words_after;
        }
        else if(!clusters.clusters.empty())
        {
            ++left_out;
        }
    }
    uploaded_bytes_ = cluster_bytes + chunk_bytes + group_bytes + word_bytes;
    unused_bytes_ = 0;
    added_serial_ += has_added ? 1 : 0;
    is_over_capacity_ = left_out > 0;
    if(is_over_capacity_)
    {
        APPLOG_WARNING("The clusters of {} of {} meshes do not fit in one buffer of this GPU, so those meshes keep their levels of detail.",
                       left_out,
                       meshes_.size());
    }
    if(held.empty())
    {
        return;
    }
    gfx::eviction::reclaim_for(uploaded_bytes_);
    const bgfx::Memory* cluster_memory = bgfx::alloc(uint32_t(cluster_bytes));
    const bgfx::Memory* chunk_memory = bgfx::alloc(uint32_t(chunk_bytes));
    const bgfx::Memory* group_memory = bgfx::alloc(uint32_t(group_bytes));
    const bgfx::Memory* word_memory = bgfx::alloc(uint32_t(word_bytes));
    auto* clusters = reinterpret_cast<cluster_record*>(cluster_memory->data);
    auto* chunks = reinterpret_cast<cluster_chunk*>(chunk_memory->data);
    auto* groups = reinterpret_cast<cluster_group_record*>(group_memory->data);
    auto* words = reinterpret_cast<uint32_t*>(word_memory->data);
    uint32_t next_cluster = 0;
    uint32_t next_chunk = 0;
    uint32_t next_group = 0;
    uint32_t next_word = 0;
    for(mesh_entry* entry : held)
    {
        const cluster_mesh& source = *entry->stored.clusters;
        entry->stored.first_chunk = next_chunk;
        for(cluster_chunk chunk : source.chunks)
        {
            chunk.first_cluster += next_cluster;
            chunks[next_chunk++] = chunk;
        }
        for(cluster_record cluster : source.clusters)
        {
            move_cluster(cluster, next_group, next_word);
            clusters[next_cluster++] = cluster;
        }
        std::copy(source.groups.begin(), source.groups.end(), groups + next_group);
        std::copy(source.words.begin(), source.words.end(), words + next_word);
        next_group += uint32_t(source.groups.size());
        next_word += uint32_t(source.words.size());
    }
    clusters_ = gpu_resource::make_uint4_buffer(cluster_memory);
    chunks_ = gpu_resource::make_uint4_buffer(chunk_memory);
    groups_ = gpu_resource::make_uint4_buffer(group_memory);
    words_ = bgfx::createIndexBuffer(word_memory, BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_INDEX32);
    gfx::eviction::note_pending_allocation(uploaded_bytes_);
}

} // namespace unravel
