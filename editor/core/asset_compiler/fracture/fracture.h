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
    /// The voxel edge of the model's finest distance field, in the object's own space: the finest the GI parts bake
    /// at. 0 when the model has no field, which gives the pieces no GI parts.
    float gi_voxel_size{0.0f};
    /// Whether that field is an unsigned shell (a sheet), and the shell's half thickness: the GI parts bake the same.
    bool gi_two_sided{false};
    float gi_two_sided_thickness{0.0f};
    /// Whether the model's cards of each material slot are two-sided (the material the slot imported with culls no
    /// face): the GI parts' cards are built the same.
    std::vector<bool> gi_two_sided_slots;
    /// Whether the model has its cards turned off: the GI parts get none either.
    bool gi_cards_disabled{false};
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

/**
 * @brief @p recipe set to cut about @p share (0 to 1) of the pieces it cuts, in the same layout: the counts its pattern
 * reads lowered (Pieces, Rings and Sectors, Slices), or its bricks grown along the sides of a model of @p size (as the
 * recipe cuts it) that hold more than one brick; with no size, longer and taller, as for a wall. No count goes below
 * what the pattern needs or above the recipe's.
 */
auto scale_piece_count(destructible_recipe recipe, float share, const math::vec3& size = math::vec3(0.0f))
    -> destructible_recipe;

/**
 * @brief Cuts @p mesh as cut_mesh does, into at most @p max_pieces pieces where the recipe can cut that few: a recipe
 * that cuts more is cut again with fewer, larger pieces (scale_piece_count), and a warning says so when even its
 * fewest are more. At 0 the recipe's pieces are kept.
 */
auto cut_mesh_within(const source_mesh& mesh, const destructible_recipe& recipe, std::uint32_t max_pieces) -> result;

/// @p v stretched by @p scale: its position by the scale, its normal by the inverse, its tangent by the scale.
auto scale_vertex(vertex v, const math::vec3& scale) -> vertex;

} // namespace unravel::fracture
