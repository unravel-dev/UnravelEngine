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

struct resident_submesh
{
    /// The LOD the pool is to hold, or triangle_lod_left_out.
    uint32_t wanted = triangle_lod_left_out;
    /// The LOD it holds, at place; triangle_lod_left_out while it holds none.
    uint32_t held = triangle_lod_left_out;
    triangle_place place;
    /// The LOD that is read, or was and has no place yet.
    uint32_t requested = triangle_lod_left_out;
};

/// A mesh whose submeshes may be in the pool. The threads that read use traced alone.
struct resident_mesh
{
    std::shared_ptr<const traced_mesh> traced;
    std::vector<resident_submesh> submeshes;
    /// It was taken out, and what is still read of it is for no one.
    bool is_removed = false;
};

/// A LOD to read.
struct lod_request
{
    std::shared_ptr<resident_mesh> mesh;
    uint32_t submesh = 0;
    uint32_t lod = 0;

    auto get_extent() const -> const traced_extent&;
};

/// What was read for a request; without rows when its file did not give them.
struct lod_rows
{
    lod_request request;
    triangle_rows_backing rows;
};

/**
 * @brief Brings the LODs that are wanted into a pool, and keeps a submesh as it is until the LOD that replaces it is there.
 *
 * Once a frame, on the main thread: want says what changed, take_requests what to read, add_rows takes what was read, in any
 * order, and place_rows uploads a part of it.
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

    /// Has the pool hold LOD @p lod of submesh @p submesh of @p mesh, once it is read, in place of what it holds of it.
    /// triangle_lod_left_out has it hold nothing, at once.
    void want(resident_mesh& mesh, uint32_t submesh, uint32_t lod);

    /// The LODs to read next: those of submeshes the pool holds nothing of, then the ones that free the most room. No more
    /// than leaves @p max_bytes read and not placed, or one.
    auto take_requests(uint64_t max_bytes) -> std::vector<lod_request>;

    /// Takes the rows read for a request. They are dropped when it is not wanted any more. One without rows is asked for again,
    /// unless its mesh is taken out.
    void add_rows(lod_rows&& read);

    /**
     * @brief Finds places for what was read and uploads it there, @p max_bytes of it at most, or one LOD. A LOD without a gap
     *        waits for one. When nothing else is on its way, the LODs that those that wait replace go first, and when the gaps
     *        are still too small, everything: the pool is then filled anew, without gaps.
     */
    void place_rows(uint64_t max_bytes, const upload_t& upload);

    /// Whether the pool holds all that is wanted.
    auto is_settled() const -> bool;

    auto get_used() const -> triangle_bytes;

private:
    auto place(lod_rows& read, const upload_t& upload) -> bool;
    auto allocate(const traced_extent& extent) -> hpp::optional<triangle_place>;
    void free_held(resident_mesh& mesh, uint32_t submesh);
    void make_gaps();
    void queue_requests();

    std::vector<std::shared_ptr<resident_mesh>> meshes_;
    std::unique_ptr<free_ranges> tree_rows_;
    std::unique_ptr<free_ranges> vertex_slots_;
    /// What is to be read, the last one first; made anew when what is wanted changed.
    std::vector<lod_request> queue_;
    bool is_queue_due_ = false;
    uint64_t requested_bytes_ = 0;
    /// What was read and has no place yet, in the order it came.
    std::vector<lod_rows> waiting_;
    uint64_t waiting_bytes_ = 0;
    /// Something came or left since the last try to place what waits, or it stopped at its limit.
    bool may_place_ = false;
};

} // namespace unravel
