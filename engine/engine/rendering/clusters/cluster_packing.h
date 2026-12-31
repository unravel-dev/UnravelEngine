#pragma once
#include <engine/engine_export.h>

#include <hpp/span.hpp>
#include <math/math.h>

#include <array>
#include <cstdint>
#include <vector>

namespace unravel
{
struct cluster_record;

/// The bits that each value in the words of a cluster takes (cluster_record::widths).
struct cluster_widths
{
    /// A vertex: how far it comes after the first one the cluster uses.
    uint32_t vertex = 0;
    /// The steps of a position along each axis: together no more than 32.
    std::array<uint32_t, 3> position{};
    /// The corner of a triangle that comes first among the cluster's vertices, and how far each of the others comes after it.
    uint32_t corner = 0;
    uint32_t span = 0;

    /// Those of a whole position.
    auto get_position_bits() const -> uint32_t
    {
        return position[0] + position[1] + position[2];
    }
    auto pack() const -> uint32_t;
    static auto unpack(uint32_t packed) -> cluster_widths;
};

/// The corners of a triangle, as places among the vertices of its cluster.
using cluster_triangle = std::array<uint32_t, 3>;

/// What the words of a cluster hold.
struct cluster_parts
{
    /// Its vertices in the mesh, and where each lies.
    hpp::span<const uint32_t> vertices;
    hpp::span<const math::vec3> positions;
    hpp::span<const cluster_triangle> triangles;
    /// A position may be off by half of this and no one sees it.
    float position_step = 0.0f;
};

/**
 * @brief Adds the words of a cluster to @p words, and to @p record what it takes to read them.
 *
 * Its first corner as three floats come first, then the positions as steps from it, the vertices, and the triangles, each of the
 * three in bits that follow one another and starting at a word of its own. The positions only tell which triangles show
 * (cluster_raster): a draw reads the vertices of the mesh.
 */
void pack_cluster(const cluster_parts& parts, cluster_record& record, std::vector<uint32_t>& words);

/// Reads the words of a cluster. MIRROR of clusters/cluster_words.sh.
class ENGINE_EXPORT packed_cluster
{
public:
    /// @param words cluster_mesh::words, which has to stay.
    packed_cluster(const cluster_record& record, hpp::span<const uint32_t> words);

    auto get_vertex(uint32_t vertex) const -> uint32_t;
    /// Off by no more than half of cluster_record::position_step along each axis, and what a float rounds.
    auto get_position(uint32_t vertex) const -> math::vec3;
    auto get_triangle(uint32_t triangle) const -> cluster_triangle;
    /// cluster_record::position_step.
    auto get_step() const -> float
    {
        return step_;
    }
    /// How far from 0 a position lies along each axis at most.
    auto get_farthest() const -> math::vec3;

private:
    hpp::span<const uint32_t> words_;
    cluster_widths widths_;
    math::vec3 least_{0.0f};
    float step_ = 0.0f;
    uint32_t first_vertex_ = 0;
    size_t positions_ = 0;
    size_t vertices_ = 0;
    size_t triangles_ = 0;
};

} // namespace unravel
