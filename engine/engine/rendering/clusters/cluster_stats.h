#pragma once

#include <algorithm>
#include <cstdint>

namespace unravel
{

/// What views let the GPU draw from clusters. What it drew of it, the GPU alone knows (gpu_draw_counts).
struct cluster_stats
{
    /// The submeshes drawn from clusters, a draw each.
    uint32_t submeshes = 0;
    /// The clusters the GPU tested.
    uint32_t tested_clusters = 0;
    /// Whether a view may need more clusters or triangles than there is room for: the GPU then raises the error it allows them
    /// as far as it has to (cluster_draw_list::get_most_coarsening).
    bool is_over_room = false;
    /// The meshes whose clusters are being read or built.
    uint32_t opening_meshes = 0;

    /// Adds what another view drew.
    void add(const cluster_stats& other)
    {
        submeshes += other.submeshes;
        tested_clusters += other.tested_clusters;
        is_over_room |= other.is_over_room;
        // Every view shares the store that opens them.
        opening_meshes = (std::max)(opening_meshes, other.opening_meshes);
    }
};

} // namespace unravel
