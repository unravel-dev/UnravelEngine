#pragma once
#include <engine/engine_export.h>

#include "cluster_store.h"

#include <base/prefetch.hpp>
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/mesh.h>

#include <hpp/span.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace unravel
{
class drawn_model;
struct model_draw;

/// cluster_instance::flags, CLUSTER_FLAG_* of clusters/clusters.sh: the winding on the target that its draw culls, and whether the
/// compute shaders may draw its small triangles themselves (cluster_draw_writer::dispatch). Above them the words of a vertex of its
/// mesh, and the low bits of its model's slot.
constexpr uint32_t cluster_flag_culls_counter_clockwise = 1;
constexpr uint32_t cluster_flag_culls_clockwise = 2;
constexpr uint32_t cluster_flag_may_fill = 4;
constexpr uint32_t cluster_vertex_words_shift = 8;
constexpr uint32_t cluster_model_slot_shift = 16;

/// A submesh in one place, as the shaders read it: cluster_instance_rows rows.
struct cluster_instance
{
    /// The rows of the matrix to offsets from the view origin.
    math::vec4 world[3] = {};
    /// cluster_placement::scale.
    float scale = 1.0f;
    /// The draw it is a part of.
    uint32_t draw = 0;
    /// cluster_flag_*.
    uint32_t flags = 0;
    /// Of the rows that only some instances have, which follow those of all: the first of what its material brings of its own
    /// (material::write_instance_constants). The matrix of the last frame, as @ref world, lies before it.
    uint32_t extra_row = 0;
    cluster_facing facing;
    /// cluster_raster::get_clip_rows.
    std::array<math::vec4, 4> clip{};
};
constexpr uint32_t cluster_instance_rows = sizeof(cluster_instance) / sizeof(cluster_row);
static_assert(sizeof(cluster_instance) == cluster_instance_rows * sizeof(cluster_row), "An instance takes whole rows.");

/// The chunks of a cluster_range in one place, for a thread group to test: a row.
struct cluster_range_draw
{
    /// Its place among the instances of the list.
    uint32_t instance = 0;
    /// In the buffer of all chunks.
    uint32_t first_chunk = 0;
    uint32_t chunk_count = 0;
    uint32_t unused = 0;
};
static_assert(sizeof(cluster_range_draw) == sizeof(cluster_row), "A range takes one row.");

/// The clusters that a phase picks, and the triangles that show of them, which its buffers have room for
/// (cluster_draw_buffers::get_room).
struct cluster_room
{
    uint32_t clusters = 0;
    uint32_t triangles = 0;
};

/// How many times larger than the view's the error allowance may get for clusters that find no room otherwise.
constexpr float cluster_most_coarsening = 128.0f;

/// The first binding stage of those that the vertex shaders of cluster draws read their buffers at (clusters/cluster_vertex.sh). The
/// textures of a material lie below it.
constexpr uint8_t cluster_vertex_first_stage = 12;

/// Whether draws of clusters can take @p mat. A vertex that a material moves may leave the bounds its cluster is culled by, and
/// the textures of the terrain that a material blends into lie at the stages of the vertex shader's buffers.
auto can_draw_clusters(const material& mat) -> bool;

/// Whether @p draw, one of @p drawn, may be drawn from clusters (draws_from_clusters), which its mesh may not have yet.
auto takes_clusters(const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool;

/**
 * @brief Whether @p draw, one of @p drawn, is drawn from the clusters in @p store, whatever level of detail it asks for. Opens
 *        those of a mesh that is new to the store; until they are there it is drawn at that level.
 * @param finest_lod The finest level of detail the model shows: a submesh with few triangles there costs less as one of the
 *        instances of that level.
 */
auto draws_from_clusters(cluster_store& store, const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool;

/// What the instances of a draw share.
struct cluster_draw_traits
{
    /// The faces its state culls (get_drawn_cull).
    cull_type cull = cull_type::none;
    /// Whether the compute shaders may draw its small triangles themselves: only for a draw whose depth is that of its triangles
    /// alone.
    bool may_fill = false;
    /// The bytes of a vertex of its mesh.
    uint32_t vertex_stride = 0;
};

/// What an instance brings besides its place.
struct cluster_instance_extras
{
    /// Its matrix in the last frame, null for one that a draw without motion holds.
    const math::mat4* prev_world = nullptr;
    /// The material whose values it is drawn with, null for those of the draw.
    const material* values = nullptr;
    /// batch_instance::model_slot.
    uint32_t model_slot = 0;
};

/**
 * @brief The draws of a view and the ranges of clusters it may see of them, which the graphics card tests chunk by chunk.
 *
 * A draw holds all that is drawn with the vertices of one mesh and one state: any submeshes in any places. The graphics card finds
 * out what shows of them, and the vertex shader which of them a vertex is of (clusters/cluster_vertex.sh).
 */
class ENGINE_EXPORT cluster_draw_list
{
public:
    void clear();

    /**
     * @brief Lists anew what @p view may see of the draws that @p add_draws adds, for a phase with room for @p room.
     *
     * Where that may be more than there is room for, the ranges of larger errors follow: the graphics card then picks the least
     * error allowance with room for all if what it picked had none (cluster_draw_writer::dispatch), so a view full of detail
     * gets coarser and no mesh goes missing.
     */
    template<typename AddDraws>
    void fill(const cluster_view& view, const cluster_room& room, AddDraws&& add_draws)
    {
        begin(view, room);
        add_draws();
        end();
    }

    /// Starts a draw, from within fill(), and returns its place among those of the list.
    auto begin_draw(const cluster_draw_traits& traits) -> uint32_t;

    /// Adds submesh @p submesh of @p mesh, which stands at @p world, to the last draw begun, with what the view may see of it.
    void add(const stored_clusters& mesh, uint32_t submesh, const math::mat4& world, const cluster_instance_extras& extras = {});

    /// Adds a draw of the instances of @p batch, and tells the batch which one it is. A batch whose mesh @p store does not hold, as
    /// one that was loaded again since its instances were taken, loses them: there is nothing to draw them from.
    template<typename Key>
    void add_batch(const cluster_store& store, batch_group_t<Key>& batch, cull_type cull, bool may_fill = false)
    {
        const stored_clusters* stored = store.find(batch.key.mesh_ptr.get());
        if(stored == nullptr)
        {
            batch.instances.clear();
            return;
        }
        batch.draw = begin_draw({cull, may_fill, batch.key.mesh_ptr->get_vertex_format().getStride()});
        const size_t count = batch.instances.size();
        for(size_t i = 0; i < count; ++i)
        {
            // The matrices lie apart from one another, and nothing read them before.
            utils::prefetch(batch.instances[std::min(i + prefetched_instances, count - 1)].world_transform_ptr);
            const batch_instance& instance = batch.instances[i];
            cluster_instance_extras extras{.prev_world = instance.prev_world_transform_ptr, .model_slot = instance.model_slot};
            if constexpr(requires { batch.key.material_ptr; })
            {
                if(batch.has_material_overrides)
                {
                    extras.values = &instance.get_material(*batch.key.material_ptr);
                }
            }
            add(*stored, instance.submesh_index, *instance.world_transform_ptr, extras);
        }
    }

    /// The view of the last fill().
    auto get_view() const -> const cluster_view&
    {
        return view_;
    }
    auto get_room() const -> const cluster_room&
    {
        return room_;
    }
    /// How many times larger than the view's the error allowance may get: 1 when all it lists has room, else
    /// cluster_most_coarsening.
    auto get_most_coarsening() const -> float
    {
        return most_coarsening_;
    }
    auto get_draw_count() const -> uint32_t
    {
        return draw_count_;
    }
    auto get_instances() const -> hpp::span<const cluster_instance>
    {
        return {instances_.data(), instances_.size()};
    }
    /// What cluster_instance::extra_row counts from the end of the instances on.
    auto get_extra_rows() const -> hpp::span<const math::vec4>
    {
        return {extra_rows_.data(), extra_rows_.size()};
    }
    /// The ranges that the view may see something of, then those that it only draws from with a larger error allowance. One may hold
    /// several of the mesh's that follow one another.
    auto get_ranges() const -> hpp::span<const cluster_range_draw>
    {
        return {ranges_.data(), ranges_.size()};
    }
    auto get_view_range_count() const -> uint32_t
    {
        return view_range_count_;
    }
    /// The chunks of all of them.
    auto get_chunk_count() const -> uint32_t
    {
        return chunk_count_;
    }
    /// The clusters in those of the view, and the most triangles it draws of them with its own allowance.
    auto get_cluster_count() const -> uint32_t
    {
        return cluster_count_;
    }
    auto get_triangle_count() const -> uint64_t
    {
        return triangle_count_;
    }
    /// Those of the draws that cluster_draw_traits::may_fill allows.
    auto get_fillable_triangle_count() const -> uint64_t
    {
        return fillable_triangle_count_;
    }

private:
    /// How many instances ahead add_batch() asks for their matrices.
    static constexpr size_t prefetched_instances = 6;

    /// Adds the rows of @p extras and returns cluster_instance::extra_row, which counts from the first extra row until end().
    auto add_extra_rows(const cluster_instance_extras& extras) -> uint32_t;
    /// Starts a list for @p view.
    void begin(const cluster_view& view, const cluster_room& room);
    /// Appends the ranges of larger errors when the view's may find no room, and the extra rows to those of the instances.
    void end();

    cluster_view view_;
    cluster_room room_;
    float most_coarsening_ = 1.0f;
    std::vector<cluster_instance> instances_;
    std::vector<math::vec4> extra_rows_;
    /// The first instance that has any.
    uint32_t first_with_extras_ = UINT32_MAX;
    /// How many draws were begun, and the traits and the flags of the last.
    uint32_t draw_count_ = 0;
    cluster_draw_traits traits_;
    uint32_t shared_flags_ = 0;
    std::vector<cluster_range_draw> ranges_;
    /// Those of larger errors, until end().
    std::vector<cluster_range_draw> coarser_ranges_;
    uint32_t view_range_count_ = 0;
    uint32_t chunk_count_ = 0;
    uint32_t cluster_count_ = 0;
    uint64_t triangle_count_ = 0;
    uint64_t fillable_triangle_count_ = 0;
};

} // namespace unravel
