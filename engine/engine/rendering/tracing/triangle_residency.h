#pragma once
#include <engine/engine_export.h>

#include "traced_mesh.h"
#include "triangle_detail.h"
#include "triangle_pool.h"

#include <engine/rendering/free_ranges.h>

#include <hpp/optional.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

/**
 * @file triangle_residency.h
 * @brief Which LODs of which submeshes a triangle_pool holds, and how it comes to hold the ones that are wanted. It touches
 *        neither the device nor files: it says what to read, takes what was read, and says where to upload it.
 */

namespace unravel
{

/// A place in the pool for one LOD of a submesh.
struct resident_lod
{
    /// The LOD the pool is to hold, or triangle_lod_left_out.
    uint32_t wanted = triangle_lod_left_out;
    /// The LOD it holds, at place; triangle_lod_left_out while it holds none.
    uint32_t held = triangle_lod_left_out;
    triangle_place place;
    /// The LOD that is read, or was and has no place yet.
    uint32_t requested = triangle_lod_left_out;
};

/// What the pool holds of a submesh: its coarsest LOD, for as long as rays are to meet it at all, and beside it the one it is
/// to be traced at when that is a finer one. So there is always something to trace while finer LODs come and go.
struct ENGINE_EXPORT resident_submesh
{
    resident_lod coarsest;
    resident_lod finer;

    /// The LOD it is to be traced at, or triangle_lod_left_out.
    auto get_wanted_lod() const -> uint32_t;
    /// The LOD it is traced at with what the pool holds, or triangle_lod_left_out.
    auto get_traced_lod() const -> uint32_t;
    /// Where that one lies.
    auto get_traced_place() const -> const triangle_place&;
    /// Whether rays are to meet it and the pool holds nothing of it yet.
    auto is_missing() const -> bool;
};

/// A mesh whose submeshes may be in the pool. The threads that read use traced alone.
struct resident_mesh
{
    std::shared_ptr<const traced_mesh> traced;
    std::vector<resident_submesh> submeshes;
    /// It was taken out, and what is still read of it is for no one.
    bool is_removed = false;

    /// The room LOD @p lod of submesh @p submesh takes.
    auto get_extent(uint32_t submesh, uint32_t lod) const -> const traced_extent&;
};

/// A LOD to read.
struct ENGINE_EXPORT lod_request
{
    std::shared_ptr<resident_mesh> mesh;
    uint32_t submesh = 0;
    uint32_t lod = 0;

    auto get_extent() const -> const traced_extent&;
    /// Whether it is the coarsest LOD of its submesh, without which there may be nothing to trace.
    auto is_coarsest() const -> bool;
    /// The place in the pool it is for.
    auto get_slot() const -> resident_lod&;
};

/// What was read for a request; without rows when its file did not give them.
struct lod_rows
{
    lod_request request;
    triangle_rows_backing rows;
};

/**
 * @brief Brings the LODs that are wanted into a pool, and keeps a finer LOD of a submesh until the one that replaces it is
 *        there. All that is wanted at a time must fit the pool; then it always gets there, and nothing is read twice.
 *
 * Once a frame, on the main thread: want says what changed, take_requests what to read, add_rows takes what was read, in any
 * order, place_rows uploads a part of it, and close_gaps moves what the pool holds to make a gap for the next part.
 */
class ENGINE_EXPORT triangle_residency
{
public:
    /// Writes rows to their place in the pool.
    using upload_t = std::function<void(const triangle_place& place, const triangle_rows_backing& rows)>;

    /// Starts over with an empty pool of @p capacity, whole rows and slots of it. What is wanted stays so.
    void reset(const triangle_bytes& capacity);

    auto add_mesh(std::shared_ptr<const traced_mesh> traced) -> std::shared_ptr<resident_mesh>;

    /// Takes @p mesh out, and what the pool holds of it.
    void remove_mesh(resident_mesh& mesh);

    /// Has rays meet submesh @p submesh of @p mesh at LOD @p lod, once it is read, and until then at the one the pool holds.
    /// triangle_lod_left_out has the pool hold nothing of it, at once.
    void want(resident_mesh& mesh, uint32_t submesh, uint32_t lod);

    /// The LODs to read next: the coarsest ones, then the ones that free the most room. No more than leaves @p max_bytes read
    /// and not placed, or one.
    auto take_requests(uint64_t max_bytes) -> std::vector<lod_request>;

    /// Takes the rows read for a request. They are dropped when it is not wanted any more. One without rows is asked for again,
    /// unless its mesh is taken out.
    void add_rows(lod_rows&& read);

    /// Finds places for what was read and uploads it there, @p max_bytes of it at most, or one LOD. One without a gap waits.
    void place_rows(uint64_t max_bytes, const upload_t& upload);

    /**
     * @brief Makes a gap for the first LOD that place_rows found none for: the moves to make, one after another and after this
     *        frame's uploads, @p max_bytes of each buffer at most, or one LOD. The next frame may upload to what they leave.
     *
     * When all gaps together are too small, finer LODs that are not wanted any more go first, before those that replace them
     * are there: at once for a coarsest LOD, for a finer one when nothing else is on its way.
     */
    auto close_gaps(uint64_t max_bytes) -> std::vector<triangle_move>;

    /// Whether the pool holds all that is wanted.
    auto is_settled() const -> bool;

    auto get_used() const -> triangle_bytes;

private:
    auto place(const lod_rows& read, const upload_t& upload) -> bool;
    auto allocate(const traced_extent& extent) -> hpp::optional<triangle_place>;
    void free_needless(resident_mesh& mesh, uint32_t submesh);
    void free_held(const resident_mesh& mesh, uint32_t submesh, resident_lod& slot);
    auto has_room(const traced_extent& extent) const -> bool;
    void drop_outdated(const traced_extent& needed);
    auto list_taken_runs(triangle_move::buffer_kind buffer) const -> std::vector<taken_run>;
    void close_gaps_of(triangle_move::buffer_kind buffer, uint32_t needed, uint64_t max_bytes, std::vector<triangle_move>& moves);
    void queue_requests();

    std::vector<std::shared_ptr<resident_mesh>> meshes_;
    std::unique_ptr<free_ranges> tree_rows_;
    std::unique_ptr<free_ranges> vertex_slots_;
    /// What is to be read, the last one first; made anew when what is wanted changed.
    std::vector<lod_request> queue_;
    bool is_queue_due_ = false;
    uint64_t requested_bytes_ = 0;
    /// What was read and has no place yet: the coarsest LODs, then the others, each in the order they came.
    std::vector<lod_rows> waiting_;
    uint64_t waiting_bytes_ = 0;
    /// The first of what waits that found no gap at the last try.
    hpp::optional<lod_request> lacking_;
};

} // namespace unravel
