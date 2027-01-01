#pragma once
#include <engine/engine_export.h>

#include "cluster_packing.h"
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
/// What an index of a draw names a vertex of a cluster with, below the place of the cluster among those drawn.
constexpr uint32_t cluster_corner_bits = 8;
static_assert(cluster_max_vertices <= 1u << cluster_corner_bits, "An index tells the vertices of a cluster apart.");
/// What the first vertex of a cluster takes of a word, and with it the most vertices of a mesh that has clusters.
constexpr uint32_t cluster_first_vertex_bits = 26;
/// The most clusters of a chunk and chunks of a range: a thread group tests one.
constexpr uint32_t cluster_chunk_size = 64;
constexpr uint32_t cluster_range_size = 64;
/// How much smaller or larger an error is taken for when several clusters are tested at once, so rounding never leaves out one.
constexpr float cluster_extent_error_slack = 1.001f;
/// The error of what nothing coarser replaces: it shows from everywhere.
constexpr float cluster_endless_error = 1.0e30f;

/// Four words the shaders read at once.
using cluster_row = std::array<uint32_t, 4>;

/**
 * @brief Clusters that were simplified as one, as the shaders read them, cluster_group_rows rows.
 *
 * A group's triangles become fewer ones, with an error, which are cut into the clusters of the next coarser level. All clusters
 * of a group switch together, so what a view draws has no cracks: a cluster is drawn where the error of the group it came from
 * does not show and that of the group it was simplified in does.
 */
struct cluster_group_record
{
    /// Where the error is measured.
    cluster_sphere bounds;
    /// Of its simplified triangles. 0 for the group that the clusters at full detail come from, cluster_endless_error for one that
    /// nothing coarser replaces.
    float error = 0.0f;
    uint32_t unused[3] = {};
};
constexpr uint32_t cluster_group_rows = sizeof(cluster_group_record) / sizeof(cluster_row);
static_assert(sizeof(cluster_group_record) == cluster_group_rows * sizeof(cluster_row), "A group takes whole rows.");

/// A cluster of a mesh as the shaders read it, cluster_record_rows rows.
struct cluster_record
{
    /// Holds its triangles.
    cluster_box bounds;
    /// In cluster_mesh::groups: the one it came from, and the one it was simplified in.
    uint32_t own_group = 0;
    uint32_t coarser_group = 0;
    /// What its triangles face.
    cluster_cone cone;
    /// Its triangles in the low byte, its vertices in the next, its level in the next.
    uint32_t counts = 0;
    /// Where its words start in cluster_mesh::words, and what it takes to read them (pack_cluster): the first vertex of the mesh
    /// that it uses, the size of a step of its positions, and cluster_widths.
    uint32_t first_word = 0;
    uint32_t first_vertex = 0;
    float position_step = 0.0f;
    uint32_t widths = 0;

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

/// What several clusters have in common, by which a view leaves all of them out.
struct cluster_extent
{
    /// Holds the bounds of the clusters.
    cluster_box bounds;
    /// Holds the groups of the clusters.
    cluster_sphere groups;
    float least_own_error = 0.0f;
    float most_coarser_error = 0.0f;
};

/// Clusters of one level of a submesh that lie together, as the shaders read them, cluster_chunk_rows rows: the graphics card
/// leaves out the chunks no cluster of which a view draws.
struct cluster_chunk
{
    cluster_extent extent;
    uint32_t first_cluster = 0;
    uint32_t cluster_count = 0;
};
constexpr uint32_t cluster_chunk_rows = sizeof(cluster_chunk) / sizeof(cluster_row);
static_assert(sizeof(cluster_chunk) == cluster_chunk_rows * sizeof(cluster_row), "A chunk takes whole rows.");

/// Chunks of one level of a submesh that lie together: the CPU leaves out the ranges no cluster of which a view draws.
struct cluster_range
{
    cluster_extent extent;
    uint32_t first_chunk = 0;
    uint32_t chunk_count = 0;
    /// Of all its chunks.
    uint32_t cluster_count = 0;
    uint32_t triangle_count = 0;
};

/// The ranges of a submesh; none for one that never draws from clusters (build_cluster_mesh).
struct clustered_submesh
{
    uint32_t first_range = 0;
    uint32_t range_count = 0;
    /// At full detail: no view draws more.
    uint32_t triangle_count = 0;
};

/// The clusters of a mesh at every level of detail.
struct cluster_mesh
{
    /// Every submesh, in the mesh's order.
    std::vector<clustered_submesh> submeshes;
    std::vector<cluster_range> ranges;
    std::vector<cluster_chunk> chunks;
    std::vector<cluster_group_record> groups;
    std::vector<cluster_record> clusters;
    /// What pack_cluster() made of each cluster. A vertex is its index in the mesh's own vertex buffer: every level of detail
    /// uses the vertices of the full one. A word follows the last cluster's.
    std::vector<uint32_t> words;

    auto get_ranges(uint32_t submesh) const -> hpp::span<const cluster_range>
    {
        const clustered_submesh& own = submeshes[submesh];
        return {ranges.data() + own.first_range, own.range_count};
    }
};

/// Moves what @p cluster names of the groups and the words of its mesh by where those come to lie in larger arrays.
void move_cluster(cluster_record& cluster, uint32_t first_group, uint32_t first_word);
/// The same of the clusters that @p chunk names.
void move_chunk(cluster_chunk& chunk, uint32_t first_cluster);

/// Whether @p view draws @p cluster, one of @p clusters, of a mesh that stands at @p placement, whichever way it faces
/// (cluster_facing).
ENGINE_EXPORT auto is_cluster_drawn(const cluster_view& view,
                                    const cluster_placement& placement,
                                    const cluster_mesh& clusters,
                                    const cluster_record& cluster) -> bool;

/// How many times the view's error allowance has to be at least for @p view to draw one of the clusters that @p extent is of, if it
/// sees them: with that of the view it may draw some where this is no more than 1, and none is ever drawn where it is
/// cluster_endless_error.
ENGINE_EXPORT auto get_least_coarsening(const cluster_view& view, const cluster_placement& placement, const cluster_extent& extent) -> float;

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

/// What the clusters of @p source are built from, to tell whether a file holds them: its triangles, and which of its submeshes
/// have enough to be drawn from clusters.
ENGINE_EXPORT auto get_cluster_mesh_fingerprint(mesh& source) -> std::string;

/// The clusters in @p file of the mesh whose get_cluster_mesh_fingerprint is @p fingerprint; nothing when the file holds those of
/// another mesh or another version, or is missing or damaged.
ENGINE_EXPORT auto read_cluster_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<cluster_mesh>;

/// Writes @p built, the clusters of the mesh whose get_cluster_mesh_fingerprint is @p fingerprint, to @p file, whole or not at
/// all.
ENGINE_EXPORT auto write_cluster_mesh_file(const fs::path& file, const std::string& fingerprint, const cluster_mesh& built)
    -> bool;

} // namespace unravel
