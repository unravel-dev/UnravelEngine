#pragma once

#include <algorithm>
#include <cstdint>

namespace unravel
{

/// What views let the GPU draw from clusters. What it drew of it, the GPU alone knows (gpu_draw_counts).
struct cluster_stats
{
    /// The submeshes drawn from clusters, each in every place it stands.
    uint32_t submeshes = 0;
    /// The clusters the GPU chooses from with the view's own error allowance: those of the ranges the CPU listed.
    uint32_t candidate_clusters = 0;
    /// The meshes whose clusters are being read or built.
    uint32_t opening_meshes = 0;

    /// Adds what another view drew.
    void add(const cluster_stats& other)
    {
        submeshes += other.submeshes;
        candidate_clusters += other.candidate_clusters;
        // Every view shares the store that opens them.
        opening_meshes = (std::max)(opening_meshes, other.opening_meshes);
    }
};

} // namespace unravel
