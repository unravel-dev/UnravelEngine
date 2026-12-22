#include "triangle_residency.h"

#include <algorithm>
#include <cassert>
#include <utility>

namespace unravel
{
namespace
{

/// The bytes of the LOD the pool holds in @p slot of submesh @p submesh of @p mesh.
auto get_held_bytes(const resident_mesh& mesh, uint32_t submesh, const resident_lod& slot) -> uint64_t
{
    return slot.held == triangle_lod_left_out ? 0 : mesh.get_extent(submesh, slot.held).get_bytes().get_total();
}

/// Calls @p visit for each place @p meshes have in the pool, with the mesh, the submesh's index and the place.
template<typename Visitor>
void for_each_slot(const std::vector<std::shared_ptr<resident_mesh>>& meshes, const Visitor& visit)
{
    for(const std::shared_ptr<resident_mesh>& mesh : meshes)
    {
        for(uint32_t index = 0; index < uint32_t(mesh->submeshes.size()); ++index)
        {
            visit(mesh, index, mesh->submeshes[index].coarsest);
            visit(mesh, index, mesh->submeshes[index].finer);
        }
    }
}

} // namespace

auto resident_submesh::get_wanted_lod() const -> uint32_t
{
    return finer.wanted != triangle_lod_left_out ? finer.wanted : coarsest.wanted;
}

auto resident_submesh::get_traced_lod() const -> uint32_t
{
    return finer.held != triangle_lod_left_out ? finer.held : coarsest.held;
}

auto resident_submesh::get_traced_place() const -> const triangle_place&
{
    return finer.held != triangle_lod_left_out ? finer.place : coarsest.place;
}

auto resident_submesh::is_missing() const -> bool
{
    return get_wanted_lod() != triangle_lod_left_out && get_traced_lod() == triangle_lod_left_out;
}

auto resident_mesh::get_extent(uint32_t submesh, uint32_t lod) const -> const traced_extent&
{
    return traced->submeshes[submesh].lods[lod].extent;
}

auto lod_request::get_extent() const -> const traced_extent&
{
    return mesh->get_extent(submesh, lod);
}

auto lod_request::is_coarsest() const -> bool
{
    return lod + 1 == mesh->traced->submeshes[submesh].lods.size();
}

auto lod_request::get_slot() const -> resident_lod&
{
    return is_coarsest() ? mesh->submeshes[submesh].coarsest : mesh->submeshes[submesh].finer;
}

void triangle_residency::reset(const triangle_bytes& capacity)
{
    tree_rows_ = std::make_unique<free_ranges>(uint32_t(capacity.trees / sizeof(triangle_row)));
    vertex_slots_ = std::make_unique<free_ranges>(uint32_t(capacity.vertices / (triangle_rows::vertex * sizeof(triangle_row))));
    for_each_slot(meshes_,
                  [](const std::shared_ptr<resident_mesh>&, uint32_t, resident_lod& slot)
                  {
                      slot.held = triangle_lod_left_out;
                  });
    is_queue_due_ = true;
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
    const resident_lods held = get_resident_lods(mesh.traced->submeshes[submesh], lod);
    resident_submesh& item = mesh.submeshes[submesh];
    if(item.coarsest.wanted == held.coarsest && item.finer.wanted == held.finer)
    {
        return;
    }
    item.coarsest.wanted = held.coarsest;
    item.finer.wanted = held.finer;
    is_queue_due_ = true;
    free_needless(mesh, submesh);
}

/// Gives back what no LOD is to replace: all of a submesh that rays are not to meet, and a finer LOD of one that is to be traced
/// at its coarsest, once that is there.
void triangle_residency::free_needless(resident_mesh& mesh, uint32_t submesh)
{
    resident_submesh& item = mesh.submeshes[submesh];
    const bool is_left_out = item.coarsest.wanted == triangle_lod_left_out;
    if(is_left_out)
    {
        free_held(mesh, submesh, item.coarsest);
    }
    if(item.finer.wanted == triangle_lod_left_out && (is_left_out || item.coarsest.held != triangle_lod_left_out))
    {
        free_held(mesh, submesh, item.finer);
    }
}

/// Lists what is wanted and neither held nor on its way, the most urgent last.
void triangle_residency::queue_requests()
{
    struct candidate
    {
        lod_request request;
        bool is_coarsest = false;
        /// What the pool holds more of once it is there.
        int64_t growth = 0;
    };
    std::vector<candidate> candidates;
    for_each_slot(meshes_,
                  [&](const std::shared_ptr<resident_mesh>& mesh, uint32_t submesh, const resident_lod& slot)
                  {
                      if(slot.wanted == triangle_lod_left_out || slot.wanted == slot.held || slot.wanted == slot.requested)
                      {
                          return;
                      }
                      candidate& item = candidates.emplace_back();
                      item.request = {mesh, submesh, slot.wanted};
                      item.is_coarsest = item.request.is_coarsest();
                      item.growth = int64_t(item.request.get_extent().get_bytes().get_total()) - int64_t(get_held_bytes(*mesh, submesh, slot));
                  });
    std::stable_sort(candidates.begin(),
                     candidates.end(),
                     [](const candidate& a, const candidate& b)
                     {
                         return a.is_coarsest != b.is_coarsest ? b.is_coarsest : a.growth > b.growth;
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
        request.get_slot().requested = request.lod;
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
        uint32_t& requested = read.request.get_slot().requested;
        requested = requested == read.request.lod ? triangle_lod_left_out : requested;
        is_queue_due_ = true;
        return;
    }
    waiting_bytes_ += bytes;
    const auto is_coarsest = [](const lod_rows& item)
    {
        return item.request.is_coarsest();
    };
    const auto next = is_coarsest(read) ? std::partition_point(waiting_.begin(), waiting_.end(), is_coarsest) : waiting_.end();
    waiting_.insert(next, std::move(read));
}

void triangle_residency::place_rows(uint64_t max_bytes, const upload_t& upload)
{
    lacking_.reset();
    uint64_t uploaded = 0;
    const auto is_done_with = [&](const lod_rows& read)
    {
        const lod_request& request = read.request;
        resident_lod& slot = request.get_slot();
        const uint64_t bytes = request.get_extent().get_bytes().get_total();
        const bool is_wanted = !request.mesh->is_removed && slot.wanted == request.lod && slot.held != request.lod;
        if(is_wanted && uploaded > 0 && uploaded + bytes > max_bytes)
        {
            return false;
        }
        if(is_wanted && !place(read, upload))
        {
            if(!lacking_)
            {
                lacking_ = request;
            }
            return false;
        }
        uploaded += is_wanted ? bytes : 0;
        waiting_bytes_ -= bytes;
        slot.requested = slot.requested == request.lod ? triangle_lod_left_out : slot.requested;
        return true;
    };
    waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(), is_done_with), waiting_.end());
}

/// Uploads @p read in place of what the pool holds for it. False when there is no gap for it.
auto triangle_residency::place(const lod_rows& read, const upload_t& upload) -> bool
{
    const auto found = allocate(read.request.get_extent());
    if(!found)
    {
        return false;
    }
    upload(*found, read.rows);
    resident_lod& slot = read.request.get_slot();
    free_held(*read.request.mesh, read.request.submesh, slot);
    slot.held = read.request.lod;
    slot.place = *found;
    free_needless(*read.request.mesh, read.request.submesh);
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

/// Gives back what @p slot, of submesh @p submesh of @p mesh, holds.
void triangle_residency::free_held(const resident_mesh& mesh, uint32_t submesh, resident_lod& slot)
{
    if(slot.held == triangle_lod_left_out)
    {
        return;
    }
    const traced_extent& extent = mesh.get_extent(submesh, slot.held);
    tree_rows_->free(slot.place.tree_row, extent.tree_rows);
    vertex_slots_->free(slot.place.vertex_slot, extent.vertex_slots);
    slot.held = triangle_lod_left_out;
}

/// Whether the gaps of each buffer, all of them together, have room for @p extent.
auto triangle_residency::has_room(const traced_extent& extent) const -> bool
{
    return tree_rows_->get_free() >= extent.tree_rows && vertex_slots_->get_free() >= extent.vertex_slots;
}

auto triangle_residency::close_gaps(uint64_t max_bytes) -> std::vector<triangle_move>
{
    std::vector<triangle_move> moves;
    if(!lacking_)
    {
        return moves;
    }
    const traced_extent& needed = lacking_->get_extent();
    if(!has_room(needed) && (lacking_->is_coarsest() || requested_bytes_ == 0))
    {
        drop_outdated(needed);
        // All that is wanted at a time fits.
        assert(has_room(needed) || requested_bytes_ > 0);
    }
    if(has_room(needed))
    {
        close_gaps_of(triangle_move::buffer_kind::trees, needed.tree_rows, max_bytes, moves);
        close_gaps_of(triangle_move::buffer_kind::vertices, needed.vertex_slots, max_bytes, moves);
    }
    return moves;
}

/// Frees finer LODs that are not wanted any more until there is room for @p needed: first those whose successors are read, and
/// last those of submeshes that have nothing else to trace.
void triangle_residency::drop_outdated(const traced_extent& needed)
{
    for(const bool spares_only_lods : {true, false})
    {
        const auto drop = [&](const resident_mesh& mesh, uint32_t submesh, resident_lod& slot)
        {
            const bool is_only_lod = mesh.submeshes[submesh].coarsest.held == triangle_lod_left_out;
            if(slot.held != slot.wanted && !has_room(needed) && !(spares_only_lods && is_only_lod))
            {
                free_held(mesh, submesh, slot);
            }
        };
        for(const lod_rows& read : waiting_)
        {
            drop(*read.request.mesh, read.request.submesh, read.request.get_slot());
        }
        for_each_slot(meshes_,
                      [&](const std::shared_ptr<resident_mesh>& mesh, uint32_t submesh, resident_lod& slot)
                      {
                          drop(*mesh, submesh, slot);
                      });
    }
}

/// What the LODs take of @p buffer.
auto triangle_residency::list_taken_runs(triangle_move::buffer_kind buffer) const -> std::vector<taken_run>
{
    const bool is_tree = buffer == triangle_move::buffer_kind::trees;
    std::vector<taken_run> runs;
    for_each_slot(meshes_,
                  [&](const std::shared_ptr<resident_mesh>& mesh, uint32_t submesh, resident_lod& slot)
                  {
                      if(slot.held != triangle_lod_left_out)
                      {
                          const traced_extent& extent = mesh->get_extent(submesh, slot.held);
                          runs.push_back(is_tree ? taken_run{&slot.place.tree_row, extent.tree_rows}
                                                 : taken_run{&slot.place.vertex_slot, extent.vertex_slots});
                      }
                  });
    return runs;
}

/// Appends to @p moves those that make a gap of @p needed units in @p buffer, @p max_bytes of them at most, or one LOD.
void triangle_residency::close_gaps_of(triangle_move::buffer_kind buffer,
                                       uint32_t needed,
                                       uint64_t max_bytes,
                                       std::vector<triangle_move>& moves)
{
    const bool is_tree = buffer == triangle_move::buffer_kind::trees;
    free_ranges& ranges = is_tree ? *tree_rows_ : *vertex_slots_;
    if(ranges.has_gap(needed))
    {
        return;
    }
    const uint32_t unit_rows = is_tree ? 1 : triangle_rows::vertex;
    const auto max_units = uint32_t(max_bytes / (unit_rows * sizeof(triangle_row)));
    for(const run_move& item : ranges.make_gap(list_taken_runs(buffer), needed, max_units))
    {
        moves.push_back({buffer, item.from * unit_rows, item.to * unit_rows, item.count * unit_rows});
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
