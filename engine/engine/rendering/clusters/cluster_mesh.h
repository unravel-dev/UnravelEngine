#pragma once
#include <engine/engine_export.h>

#include "cluster_view.h"

#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>
#include <hpp/span.hpp>
#include <math/math.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace unravel
{
class mesh;

/// The extension of the file that keeps the clusters of a mesh (get_cluster_mesh_file).
constexpr const char* cluster_mesh_extension = ".clusters";

/// The most triangles and vertices of a cluster: a triangle names its corners by a byte each. The triangles of a mesh with
/// hard edges share few vertices, so more vertices than triangles fill its clusters. MIRRORED, with the other constants here,
/// by clusters/clusters.sh.
constexpr uint32_t cluster_max_triangles = 128;
constexpr uint32_t cluster_max_vertices = 192;
/// The most clusters of a chunk: a thread group tests one.
constexpr uint32_t cluster_chunk_size = 64;
/// The error of what nothing coarser replaces: it shows from everywhere.
constexpr float cluster_endless_error = 1.0e30f;

/// Four words the shaders read at once.
using cluster_row = std::array<uint32_t, 4>;

/**
 * @brief A cluster of a mesh as the shaders read it, cluster_record_rows rows.
 *
 * Clusters are simplified in groups: a group's triangles become fewer ones, with an error, which are cut into the
 * clusters of the next coarser level. All clusters of a group switch together, so what a view draws has no cracks: a
 * cluster is drawn where the error of its own triangles does not show and that of the group it was simplified in does.
 */
struct cluster_record
{
    /// Holds its triangles.
    cluster_sphere bounds;
    /// The finer group it was simplified from: where @ref own_error is measured. Its own bounds at full detail.
    cluster_sphere own_group;
    /// The group it was simplified in: where @ref coarser_error is measured.
    cluster_sphere coarser_group;
    /// 0 at full detail.
    float own_error = 0.0f;
    /// cluster_endless_error for one that nothing coarser replaces.
    float coarser_error = cluster_endless_error;
    /// In cluster_mesh::words: its vertices, a word each, then its triangles, a word each (a byte a corner).
    uint32_t first_word = 0;
    /// Its triangles in the low byte, its vertices in the next, its level in the next.
    uint32_t counts = 0;
    /// What its triangles face.
    cluster_cone cone;

    auto get_triangle_count() const -> uint32_t
    {
        return counts & 0xFFu;
    }
    auto get_vertex_count() const -> uint32_t
    {
        return (counts >> 8u) & 0xFFu;
    }
    /// 0 at full detail.
    auto get_level() const -> uint32_t
    {
        return (counts >> 16u) & 0xFFu;
    }
};
constexpr uint32_t cluster_record_rows = sizeof(cluster_record) / sizeof(cluster_row);
static_assert(sizeof(cluster_record) == cluster_record_rows * sizeof(cluster_row), "A cluster takes whole rows.");

/// Clusters of one level of a submesh that lie together, and what they have in common: the CPU leaves out the chunks no
/// cluster of which a view draws.
struct cluster_chunk
{
    uint32_t first_cluster = 0;
    uint32_t cluster_count = 0;
    /// Of all its clusters.
    uint32_t triangle_count = 0;
    /// Holds the bounds of its clusters.
    cluster_sphere bounds;
    /// Holds both groups of each of its clusters.
    cluster_sphere groups;
    float least_own_error = 0.0f;
    float most_coarser_error = 0.0f;
};

/// The chunks of a submesh; none for one that never draws from clusters (build_cluster_mesh).
struct clustered_submesh
{
    uint32_t first_chunk = 0;
    uint32_t chunk_count = 0;
};

/// The clusters of a mesh at every level of detail.
struct cluster_mesh
{
    /// Every submesh, in the mesh's order.
    std::vector<clustered_submesh> submeshes;
    std::vector<cluster_chunk> chunks;
    std::vector<cluster_record> clusters;
    /// What cluster_record::first_word counts in. A vertex is its index in the mesh's own vertex buffer: every level of
    /// detail uses the vertices of the full one.
    std::vector<uint32_t> words;

    auto get_chunks(uint32_t submesh) const -> hpp::span<const cluster_chunk>
    {
        const clustered_submesh& range = submeshes[submesh];
        return {chunks.data() + range.first_chunk, range.chunk_count};
    }
};

/// Whether @p view draws @p cluster of a mesh that stands at @p placement, whichever way it faces (cluster_facing).
ENGINE_EXPORT auto is_cluster_drawn(const cluster_view& view, const cluster_placement& placement, const cluster_record& cluster)
    -> bool;

/// Whether @p view may draw a cluster of @p chunk: true whenever is_cluster_drawn is for one of them, also when the view allows
/// errors up to @p most_coarsening times as large.
ENGINE_EXPORT auto may_draw_chunk(const cluster_view& view,
                                  const cluster_placement& placement,
                                  const cluster_chunk& chunk,
                                  float most_coarsening = 1.0f) -> bool;

/// The file beside the compiled mesh at @p compiled_mesh_path that keeps its clusters (load_or_build_cluster_mesh).
ENGINE_EXPORT auto get_cluster_mesh_file(const std::string& compiled_mesh_path) -> std::string;

/**
 * @brief Cuts the full detail of the submeshes of @p source that draw from clusters (takes_clusters), those with many
 *        triangles that no bone moves, into clusters, and simplifies them level by level until nothing gets simpler.
 *
 * Slow: run it off the main thread, on a mesh no one changes or releases meanwhile (the caller holds it on the main
 * thread, which also releases it: a mesh frees GPU buffers).
 *
 * @param is_parallel Spreads the submeshes over the background pool. Not for a caller that runs on that pool itself, as a
 *        loop over meshes does: its threads would wait for one another.
 */
ENGINE_EXPORT auto build_cluster_mesh(mesh& source, bool is_parallel = true) -> cluster_mesh;

/// The clusters of @p source: from @p file when it holds them for the mesh's data as it is now, else built and written
/// there. An empty @p file keeps nothing. Runs as build_cluster_mesh does.
ENGINE_EXPORT auto load_or_build_cluster_mesh(mesh& source, const fs::path& file) -> cluster_mesh;

/// The clusters of the mesh whose fingerprint is @p fingerprint from @p file; nothing when the file holds another mesh or
/// another version, or is missing or damaged.
ENGINE_EXPORT auto read_cluster_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<cluster_mesh>;

/// Writes @p built, the clusters of the mesh whose fingerprint is @p fingerprint, to @p file, whole or not at all.
ENGINE_EXPORT auto write_cluster_mesh_file(const fs::path& file, const std::string& fingerprint, const cluster_mesh& built)
    -> bool;

} // namespace unravel
