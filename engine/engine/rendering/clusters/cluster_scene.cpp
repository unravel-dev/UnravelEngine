#include "cluster_scene.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_triangles.h>
#include <engine/rendering/model.h>
#include <engine/rendering/skinning_palette_buffer.h>

#include <graphics/graphics.h>
#include <logging/logging.h>

#include <algorithm>
#include <limits>

namespace unravel
{
namespace
{

/// The frames a mesh no model shows is kept for.
constexpr uint32_t unused_mesh_frames = 600;
/// The least rows the buffers of a frame are made for.
constexpr uint32_t least_frame_rows = 256;

auto make_instance(const cluster_placement& placement) -> cluster_instance
{
    cluster_instance instance;
    skinning_palette_rows::pack_bone(placement.world, instance.world);
    instance.scale = placement.scale;
    instance.is_mirrored = math::is_mirrored(placement.world) ? 1u : 0u;
    return instance;
}

} // namespace

cluster_scene::~cluster_scene()
{
    *is_cancelled_ = true;
    gpu_resource::destroy_handle(clusters_);
    gpu_resource::destroy_handle(rows_);
    gpu_resource::destroy_handle(instance_rows_.handle);
    gpu_resource::destroy_handle(chunk_rows_.handle);
}

void cluster_scene::frame_rows::upload(const void* rows, uint32_t row_count)
{
    if(!bgfx::isValid(handle) || capacity < row_count)
    {
        gpu_resource::destroy_handle(handle);
        capacity = gpu_resource::grow_capacity(capacity, row_count, least_frame_rows);
        handle = gpu_resource::make_dynamic_uint4_buffer(capacity);
    }
    bgfx::update(handle, 0, bgfx::copy(rows, row_count * uint32_t(sizeof(cluster_row))));
}

void cluster_scene::begin_view(const cluster_view& view, const math::vec3& origin)
{
    view_ = view;
    origin_ = origin;
    instances_.clear();
    chunks_.clear();
    cluster_count_ = 0;
    update_meshes();
}

void cluster_scene::add_model(tpp::thread_pool& pool, const model& mdl, const submesh_pose_mat4& pose, const math::mat4& world)
{
    const mesh_entry* entry = find_or_add_mesh(pool, mdl.get_lod(0));
    if(entry == nullptr || !entry->is_uploaded)
    {
        return;
    }
    for(uint32_t submesh = 0; submesh < uint32_t(entry->clusters->submeshes.size()); ++submesh)
    {
        const auto chunks = entry->clusters->get_chunks(submesh);
        const mesh::submesh* info = entry->source->get_submesh(submesh, 0);
        if(chunks.empty() || info == nullptr)
        {
            continue;
        }
        const auto mat = mdl.find_loaded_render_material(info->data_group_id);
        if(mat == nullptr || !is_material_drawn_in(*mat, model_material_pass::deferred))
        {
            continue;
        }
        pose.for_each_placement(submesh,
                                world,
                                [&](const math::mat4& placed)
                                {
                                    add_submesh(*entry, chunks, placed);
                                });
    }
}

/// Adds the chunks of a submesh that stands at @p world, and its instance when there are any.
void cluster_scene::add_submesh(const mesh_entry& entry, hpp::span<const cluster_chunk> chunks, const math::mat4& world)
{
    const auto placement = cluster_placement::make(world, origin_);
    const auto instance = uint32_t(instances_.size());
    const size_t chunks_before = chunks_.size();
    for(const cluster_chunk& chunk : chunks)
    {
        if(may_draw_chunk(view_, placement, chunk))
        {
            chunks_.push_back({instance, entry.first_cluster + chunk.first_cluster, chunk.cluster_count});
            cluster_count_ += chunk.cluster_count;
        }
    }
    if(chunks_.size() > chunks_before)
    {
        instances_.push_back(make_instance(placement));
    }
}

auto cluster_scene::end_view() -> bool
{
    if(chunks_.empty() || !bgfx::isValid(clusters_) || !bgfx::isValid(rows_))
    {
        return false;
    }
    instance_rows_.upload(instances_.data(), uint32_t(instances_.size()) * cluster_instance_rows);
    chunk_rows_.upload(chunks_.data(), uint32_t(chunks_.size()));
    return true;
}

auto cluster_scene::get_opening_meshes() const -> uint32_t
{
    return uint32_t(std::count_if(meshes_.begin(),
                                  meshes_.end(),
                                  [](const auto& item)
                                  {
                                      return item.second.job.valid();
                                  }));
}

auto cluster_scene::get_chunk_count() const -> uint32_t
{
    return uint32_t(chunks_.size());
}

auto cluster_scene::get_cluster_count() const -> uint32_t
{
    return cluster_count_;
}

void cluster_scene::bind_clusters(uint8_t stage) const
{
    bgfx::setBuffer(stage, clusters_, bgfx::Access::Read);
}

void cluster_scene::bind_rows(uint8_t stage) const
{
    bgfx::setBuffer(stage, rows_, bgfx::Access::Read);
}

void cluster_scene::bind_instances(uint8_t stage) const
{
    bgfx::setBuffer(stage, instance_rows_.handle, bgfx::Access::Read);
}

void cluster_scene::bind_chunks(uint8_t stage) const
{
    bgfx::setBuffer(stage, chunk_rows_.handle, bgfx::Access::Read);
}

/// The entry of the mesh @p handle names, used by this view; it starts being opened when it is new. Null while the mesh is
/// not loaded.
auto cluster_scene::find_or_add_mesh(tpp::thread_pool& pool, const asset_handle<mesh>& handle) -> mesh_entry*
{
    const std::shared_ptr<mesh> source = handle.is_ready() ? handle.get() : nullptr;
    if(source == nullptr)
    {
        return nullptr;
    }
    const auto [found, is_new] = meshes_.try_emplace(source.get());
    mesh_entry& entry = found->second;
    entry.last_used_frame = gfx::get_render_frame();
    if(is_new)
    {
        entry.source = source;
        open_mesh(pool, entry, get_compiled_mesh_file(handle));
    }
    return &entry;
}

void cluster_scene::open_mesh(tpp::thread_pool& pool, mesh_entry& entry, const fs::path& compiled_file)
{
    const fs::path file = compiled_file.empty() ? fs::path() : fs::path(get_cluster_mesh_file(compiled_file.string()));
    entry.job = open_beside_mesh(pool,
                                 "Mesh Clusters",
                                 entry.source,
                                 [file, is_cancelled = is_cancelled_](mesh& source)
                                 {
                                     return *is_cancelled ? cluster_mesh() : load_or_build_cluster_mesh(source, file);
                                 });
}

/// Takes the meshes opened since, lets go of those no model shows any more, and makes the buffers anew once every new mesh is
/// there. What the buffers hold of a mesh that went stays until then.
void cluster_scene::update_meshes()
{
    const uint32_t frame = gfx::get_render_frame();
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        mesh_entry& entry = it->second;
        if(entry.job.valid() && entry.job.is_ready())
        {
            entry.clusters = entry.job.get();
            entry.job = {};
            is_outdated_ = is_outdated_ || !entry.clusters->clusters.empty();
        }
        if(!entry.job.valid() && frame - entry.last_used_frame > unused_mesh_frames)
        {
            // It may make room for a mesh that was left out.
            is_outdated_ = is_outdated_ || (is_over_capacity_ && entry.is_uploaded);
            it = meshes_.erase(it);
            continue;
        }
        ++it;
    }
    if(is_outdated_ && get_opening_meshes() == 0)
    {
        upload_meshes();
        is_outdated_ = false;
    }
}

void cluster_scene::upload_meshes()
{
    APP_SCOPE_PERF("Rendering/Upload Clusters");
    gpu_resource::destroy_handle(clusters_);
    gpu_resource::destroy_handle(rows_);
    const uint64_t most_bytes = std::min<uint64_t>(gpu_resource::get_max_uint4_buffer_bytes(), std::numeric_limits<uint32_t>::max());
    uint64_t cluster_bytes = 0;
    uint64_t row_bytes = 0;
    std::vector<mesh_entry*> held;
    for(auto& [key, entry] : meshes_)
    {
        const uint64_t clusters_after = cluster_bytes + entry.clusters->clusters.size() * sizeof(cluster_record);
        const uint64_t rows_after = row_bytes + entry.clusters->rows.size() * sizeof(cluster_row);
        entry.is_uploaded = clusters_after <= most_bytes && rows_after <= most_bytes;
        if(entry.is_uploaded)
        {
            held.push_back(&entry);
            cluster_bytes = clusters_after;
            row_bytes = rows_after;
        }
    }
    is_over_capacity_ = held.size() < meshes_.size();
    if(is_over_capacity_)
    {
        APPLOG_WARNING("The clusters of {} of {} meshes do not fit in one buffer of this GPU, so the cluster views leave them out.",
                       meshes_.size() - held.size(),
                       meshes_.size());
    }
    if(cluster_bytes == 0)
    {
        return;
    }
    gfx::eviction::reclaim_for(cluster_bytes + row_bytes);
    const bgfx::Memory* cluster_memory = bgfx::alloc(uint32_t(cluster_bytes));
    const bgfx::Memory* row_memory = bgfx::alloc(uint32_t(row_bytes));
    auto* clusters = reinterpret_cast<cluster_record*>(cluster_memory->data);
    auto* rows = reinterpret_cast<cluster_row*>(row_memory->data);
    uint32_t next_cluster = 0;
    uint32_t next_row = 0;
    for(mesh_entry* entry : held)
    {
        entry->first_cluster = next_cluster;
        for(cluster_record cluster : entry->clusters->clusters)
        {
            cluster.first_row += next_row;
            clusters[next_cluster++] = cluster;
        }
        std::copy(entry->clusters->rows.begin(), entry->clusters->rows.end(), rows + next_row);
        next_row += uint32_t(entry->clusters->rows.size());
    }
    clusters_ = gpu_resource::make_uint4_buffer(cluster_memory);
    rows_ = gpu_resource::make_uint4_buffer(row_memory);
    gfx::eviction::note_pending_allocation(cluster_bytes + row_bytes);
}

} // namespace unravel
