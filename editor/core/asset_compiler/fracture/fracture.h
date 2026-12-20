#pragma once

#include <engine/physics/destruction/destructible_recipe.h>
#include <math/math.h>

#include <cstdint>
#include <string>
#include <vector>

namespace unravel::fracture
{

/// A vertex of the mesh to cut, with every attribute the pieces keep.
struct vertex
{
    math::vec3 position{0.0f};
    math::vec3 normal{0.0f, 1.0f, 0.0f};
    /// The tangent, and in w the sign of the bitangent.
    math::vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    math::vec2 uv0{0.0f};
    math::vec2 uv1{0.0f};
    math::vec4 color{1.0f};
};

/// The mesh to cut, in the object's own space, as one triangle list.
struct source_mesh
{
    std::vector<vertex> vertices;
    /// Three per triangle.
    std::vector<std::uint32_t> indices;
    /// The material slot of each triangle.
    std::vector<std::uint32_t> triangle_materials;
    /// How many material slots the mesh has. The faces a cut opens use the slot after the last.
    std::uint32_t material_count{1};
};

/// One piece of a cut mesh.
struct piece
{
    std::vector<vertex> vertices;
    /// Three per triangle, wound as the source mesh winds its triangles.
    std::vector<std::uint32_t> indices;
    /// The material slot of each triangle; source_mesh::material_count marks a face the cut opened.
    std::vector<std::uint32_t> triangle_materials;
    /// The piece's corners, each once: the points its convex hull is made from.
    std::vector<math::vec3> hull_points;
    math::vec3 center_of_mass{0.0f};
    /// Cubic meters.
    float volume{0.0f};
    math::vec3 bounds_min{0.0f};
    math::vec3 bounds_max{0.0f};
    /// The chunk the piece belongs to: a group of pieces cut inside one larger cell. Chunks are numbered from 0 with no
    /// gap, and each holds a piece.
    std::uint32_t chunk{0};
    /// Whether the piece's surface has no holes, so its volume is exact. An open source mesh gives open pieces.
    bool closed{true};
};

/// Two pieces that touch across a cut face: what holds them together.
struct bond
{
    std::uint32_t a{0};
    std::uint32_t b{0};
    /// The area of the face they share, square meters.
    float area{0.0f};
    /// The middle of the shared face.
    math::vec3 centroid{0.0f};
    /// The shared face's normal, pointing from a to b: a cut for a scale needs it to bring the area back.
    math::vec3 normal{0.0f};
};

/// What a cut gives.
struct result
{
    std::vector<piece> pieces;
    /// Sorted by a, then b; a < b.
    std::vector<bond> bonds;
    /// Source edges with a face on one side only: an open mesh, whose cut faces may have gaps.
    std::uint32_t open_edge_count{0};
    /// Pieces that joined a neighbour for being smaller than the recipe's minimum volume.
    std::uint32_t merged_piece_count{0};
    /// Outlines of cut faces that did not close, so no face was made for them.
    std::uint32_t open_cap_outlines{0};
    /// Problems to show the user, each a full sentence.
    std::vector<std::string> warnings;
};

/**
 * @brief Cuts @p mesh into pieces as @p recipe lays them out: the pieces with the faces the cuts open and the chunk
 * each falls in, and the bonds between pieces that touch. The same mesh and recipe give the same pieces. Runs its
 * cells on the calling thread's parallel pool.
 */
auto cut_mesh(const source_mesh& mesh, const destructible_recipe& recipe) -> result;

} // namespace unravel::fracture
