#pragma once

#include <algorithm>
#include <cstdint>

namespace unravel
{

/// What views drew from clusters. The numbers of clusters drawn, their triangles and the lost ones are the GPU's: they come
/// a few frames late, while the statistics are shown (pipeline_stats::request_view_counts) or a debug view of the clusters
/// is.
struct cluster_stats
{
    /// The submeshes drawn from clusters, a draw each.
    uint32_t submeshes = 0;
    /// The clusters the GPU tested, and those of them it drew.
    uint32_t tested_clusters = 0;
    uint32_t drawn_clusters = 0;
    uint32_t drawn_triangles = 0;
    /// The triangles that found no room in the index buffer: the submeshes they belong to are missing from the image.
    uint32_t lost_triangles = 0;
    /// How many times larger than asked for the allowed error is in the view where it is largest: more than 1 where the
    /// triangles would have found no room.
    float coarsening = 1.0f;
    /// The meshes whose clusters are being read or built.
    uint32_t opening_meshes = 0;

    /// Adds what the graphics card counted of a view whose index buffer has room for @p capacity triangles.
    void add_drawn(uint32_t clusters, uint32_t triangles, uint32_t capacity)
    {
        const uint32_t drawn = (std::min)(triangles, capacity);
        drawn_clusters += clusters;
        drawn_triangles += drawn;
        lost_triangles += triangles - drawn;
    }

    /// Adds what another view drew.
    void add(const cluster_stats& other)
    {
        submeshes += other.submeshes;
        tested_clusters += other.tested_clusters;
        drawn_clusters += other.drawn_clusters;
        drawn_triangles += other.drawn_triangles;
        lost_triangles += other.lost_triangles;
        coarsening = (std::max)(coarsening, other.coarsening);
        // Every view shares the store that opens them.
        opening_meshes = (std::max)(opening_meshes, other.opening_meshes);
    }
};

} // namespace unravel
