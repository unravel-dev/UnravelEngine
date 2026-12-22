#include "triangle_residency.h"

#include <logging/logging.h>

#include <algorithm>
#include <cassert>
#include <utility>

namespace unravel
{
namespace
{

/// The bytes of the LOD the pool holds of @p submesh of @p mesh.
auto get_held_bytes(const resident_mesh& mesh, uint32_t submesh) -> uint64_t
{
    const uint32_t held = mesh.submeshes[submesh].held;
    return held == triangle_lod_left_out ? 0 : mesh.traced->submeshes[submesh].lods[held].extent.get_bytes().get_total();
}

} // namespace

auto lod_request::get_extent() const -> const traced_extent&
{
    return mesh->traced->submeshes[submesh].lods[lod].extent;
}

void triangle_residency::reset(const triangle_bytes& capacity)
{
    tree_rows_ = std::make_unique<free_ranges>(uint32_t(capacity.trees / sizeof(triangle_row)));
    vertex_slots_ = std::make_unique<free_ranges>(uint32_t(capacity.vertices / (triangle_rows::vertex * sizeof(triangle_row))));
    for(const std::shared_ptr<resident_mesh>& mesh : meshes_)
    {
        for(resident_submesh& submesh : mesh->submeshes)
        {
            submesh.held = triangle_lod_left_out;
        }
    }
    is_queue_due_ = true;
    may_place_ = true;
}

auto triangle_residency::add_mesh(std::shared_ptr<const traced_mesh> traced) -> std::shared_ptr<resident_mesh>
{
    auto mesh = std::make_shared<resident_mesh>();
    mesh->submeshes.resize(traced->submeshes.size());
    mesh->traced = std::move(traced);
    meshes_.push_back(mesh);
    return mesh;
}

void triangle_residency::remove_mesh(resident_mesh& mesh)
{
    for(uint32_t submesh = 0; submesh < uint32_t(mesh.submeshes.size()); ++submesh)
    {
        want(mesh, submesh, triangle_lod_left_out);
    }
    mesh.is_removed = true;
    meshes_.erase(std::remove_if(meshes_.begin(),
                                 meshes_.end(),
                                 [&](const std::shared_ptr<resident_mesh>& item)
                                 {
                                     return item.get() == &mesh;
                                 }),
                  meshes_.end());
}

void triangle_residency::want(resident_mesh& mesh, uint32_t submesh, uint32_t lod)
{
    uint32_t& wanted = mesh.submeshes[submesh].wanted;
    if(wanted == lod)
    {
        return;
    }
    wanted = lod;
    is_queue_due_ = true;
    // What waits may be for no one now.
    may_place_ = true;
    if(lod == triangle_lod_left_out)
    {
        free_held(mesh, submesh);
    }
}

/// Lists what is wanted and neither held nor on its way, the most urgent last.
void triangle_residency::queue_requests()
{
    struct candidate
    {
        lod_request request;
        bool is_missing = false;
        /// What the pool holds more of once it is there.
        int64_t growth = 0;
    };
    std::vector<candidate> candidates;
    for(const std::shared_ptr<resident_mesh>& mesh : meshes_)
    {
        for(uint32_t index = 0; index < uint32_t(mesh->submeshes.size()); ++index)
        {
            const resident_submesh& submesh = mesh->submeshes[index];
            if(submesh.wanted == triangle_lod_left_out || submesh.wanted == submesh.held || submesh.wanted == submesh.requested)
            {
                continue;
            }
            candidate& item = candidates.emplace_back();
            item.request = {mesh, index, submesh.wanted};
            item.is_missing = submesh.held == triangle_lod_left_out;
            item.growth = int64_t(item.request.get_extent().get_bytes().get_total()) - int64_t(get_held_bytes(*mesh, index));
        }
    }
    std::stable_sort(candidates.begin(),
                     candidates.end(),
                     [](const candidate& a, const candidate& b)
                     {
                         return a.is_missing != b.is_missing ? b.is_missing : a.growth > b.growth;
                     });
    queue_.clear();
    for(candidate& item : candidates)
    {
        queue_.push_back(std::move(item.request));
    }
    is_queue_due_ = false;
}

auto triangle_residency::take_requests(uint64_t max_bytes) -> std::vector<lod_request>
{
    if(is_queue_due_)
    {
        queue_requests();
    }
    std::vector<lod_request> taken;
    while(!queue_.empty())
    {
        const uint64_t ahead = requested_bytes_ + waiting_bytes_;
        const uint64_t bytes = queue_.back().get_extent().get_bytes().get_total();
        if(ahead > 0 && ahead + bytes > max_bytes)
        {
            break;
        }
        lod_request request = std::move(queue_.back());
        queue_.pop_back();
        request.mesh->submeshes[request.submesh].requested = request.lod;
        requested_bytes_ += bytes;
        taken.push_back(std::move(request));
    }
    return taken;
}

void triangle_residency::add_rows(lod_rows&& read)
{
    const uint64_t bytes = read.request.get_extent().get_bytes().get_total();
    assert(requested_bytes_ >= bytes);
    requested_bytes_ -= bytes;
    if(read.rows.trees == nullptr)
    {
        uint32_t& requested = read.request.mesh->submeshes[read.request.submesh].requested;
        requested = requested == read.request.lod ? triangle_lod_left_out : requested;
        is_queue_due_ = true;
        return;
    }
    waiting_bytes_ += bytes;
    waiting_.push_back(std::move(read));
    may_place_ = true;
}

void triangle_residency::place_rows(uint64_t max_bytes, const upload_t& upload)
{
    if(waiting_.empty() || (!may_place_ && requested_bytes_ > 0))
    {
        return;
    }
    may_place_ = false;
    uint64_t uploaded = 0;
    const auto is_done_with = [&](lod_rows& read)
    {
        const lod_request& request = read.request;
        resident_submesh& submesh = request.mesh->submeshes[request.submesh];
        const uint64_t bytes = request.get_extent().get_bytes().get_total();
        const bool is_wanted = !request.mesh->is_removed && submesh.wanted == request.lod && submesh.held != request.lod;
        if(is_wanted && uploaded > 0 && uploaded + bytes > max_bytes)
        {
            may_place_ = true;
            return false;
        }
        if(is_wanted && !place(read, upload))
        {
            return false;
        }
        uploaded += is_wanted ? bytes : 0;
        waiting_bytes_ -= bytes;
        submesh.requested = submesh.requested == request.lod ? triangle_lod_left_out : submesh.requested;
        return true;
    };
    waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(), is_done_with), waiting_.end());
    if(uploaded == 0 && !waiting_.empty() && requested_bytes_ == 0)
    {
        make_gaps();
    }
}

/// Uploads @p read in place of the LOD the pool holds of its submesh. False when there is no gap for it.
auto triangle_residency::place(lod_rows& read, const upload_t& upload) -> bool
{
    const auto found = allocate(read.request.get_extent());
    if(!found)
    {
        return false;
    }
    upload(*found, read.rows);
    free_held(*read.request.mesh, read.request.submesh);
    resident_submesh& submesh = read.request.mesh->submeshes[read.request.submesh];
    submesh.held = read.request.lod;
    submesh.place = *found;
    return true;
}

/// Room for @p extent in both buffers; nothing when one of them has no gap large enough, and then none is taken.
auto triangle_residency::allocate(const traced_extent& extent) -> hpp::optional<triangle_place>
{
    const auto tree_row = tree_rows_->allocate(extent.tree_rows);
    if(!tree_row)
    {
        return {};
    }
    const auto vertex_slot = vertex_slots_->allocate(extent.vertex_slots);
    if(!vertex_slot)
    {
        tree_rows_->free(*tree_row, extent.tree_rows);
        return {};
    }
    return triangle_place{*tree_row, *vertex_slot};
}

void triangle_residency::free_held(resident_mesh& mesh, uint32_t submesh)
{
    resident_submesh& item = mesh.submeshes[submesh];
    if(item.held == triangle_lod_left_out)
    {
        return;
    }
    const traced_extent& extent = mesh.traced->submeshes[submesh].lods[item.held].extent;
    tree_rows_->free(item.place.tree_row, extent.tree_rows);
    vertex_slots_->free(item.place.vertex_slot, extent.vertex_slots);
    item.held = triangle_lod_left_out;
    may_place_ = true;
}

/// Makes room for what waits when nothing else is on its way: it gets the LODs it replaces, then the whole pool.
void triangle_residency::make_gaps()
{
    for(const lod_rows& read : waiting_)
    {
        free_held(*read.request.mesh, read.request.submesh);
    }
    if(!may_place_)
    {
        APPLOG_TRACE("The gaps in the pool of the scene's triangles are too small for {} submeshes, so it is filled anew.", waiting_.size());
        reset({uint64_t(tree_rows_->get_count()) * sizeof(triangle_row),
               uint64_t(vertex_slots_->get_count()) * triangle_rows::vertex * sizeof(triangle_row)});
    }
}

auto triangle_residency::is_settled() const -> bool
{
    return !is_queue_due_ && queue_.empty() && requested_bytes_ == 0 && waiting_.empty();
}

auto triangle_residency::get_used() const -> triangle_bytes
{
    traced_extent used;
    used.tree_rows = tree_rows_->get_used();
    used.vertex_slots = vertex_slots_->get_used();
    return used.get_bytes();
}

} // namespace unravel
