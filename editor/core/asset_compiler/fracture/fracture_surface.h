#pragma once

#include "fracture.h"
#include "fracture_geometry.h"

#include <cstdint>
#include <vector>

namespace unravel::fracture
{

/// A face of a cut piece that lies on a cut plane: what bonds the piece to the piece on the plane's other side.
struct cap_triangle
{
    std::uint64_t key{0};
    /// Points away from the piece.
    math::vec3 normal{0.0f};
    std::array<math::vec3, 3> corners{};
};

/// A piece as the cut makes it, before bonds and merging.
struct cut_piece
{
    piece data;
    std::vector<cap_triangle> caps;
};

/**
 * @brief A surface being cut: corners carry attributes and a position id, so polygons that share a position share
 * it exactly, even where their attributes differ (a texture seam). Polygons turn counter-clockwise about their
 * outward normal.
 */
struct cut_surface
{
    struct polygon
    {
        std::vector<std::uint32_t> corners;
        std::uint32_t material{0};
        /// For a face the cut opened: the plane it lies on.
        std::uint64_t plane_key{0};
        bool is_cap{false};
    };

    std::vector<math::vec3> positions;
    std::vector<vertex> vertices;
    /// The position id of each vertex.
    std::vector<std::uint32_t> vertex_positions;
    std::vector<polygon> polygons;
};

/// What a cut needs besides its plane.
struct clip_settings
{
    float epsilon{1e-5f};
    /// Meters per texture repeat on the faces the cut opens.
    float interior_uv_scale{1.0f};
    /// The material slot of the faces the cut opens.
    std::uint32_t interior_material{0};
};

/// Keeps the part of @p surface inside @p plane. The holes the cut opens stay open until add_cell_caps closes them.
void clip_surface(cut_surface& surface, const cell_plane& plane, float epsilon);

/**
 * @brief Closes @p surface, already clipped by every face of @p cell, with a face on each cell face it reaches: the
 * outline the cut left on that face, joined along the face's own edges. A cell face no outline reaches is closed
 * whole when its middle is inside the mesh, which @p inside_tree answers (null for an open mesh: such faces stay
 * open). Returns how many outlines could not be closed.
 */
auto add_cell_caps(cut_surface& surface,
                   const convex_polyhedron& cell,
                   const triangle_tree* inside_tree,
                   const clip_settings& settings) -> std::uint32_t;

/**
 * @brief Splits @p surface into its connected parts, each a piece of chunk @p chunk. Triangles turn clockwise about
 * their outward normal when @p clockwise is set, counter-clockwise otherwise.
 */
auto split_into_pieces(const cut_surface& surface, std::uint32_t chunk, bool clockwise) -> std::vector<cut_piece>;

} // namespace unravel::fracture
