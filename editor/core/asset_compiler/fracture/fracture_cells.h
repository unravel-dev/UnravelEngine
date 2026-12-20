#pragma once

#include "fracture_geometry.h"

#include <engine/physics/destruction/destructible_recipe.h>

#include <cstdint>
#include <vector>

namespace unravel::fracture
{

/// A convex region of space whose part of the mesh becomes one piece (or several, when that part falls apart).
struct cell
{
    /// The region; each face carries the plane that made it.
    convex_polyhedron shape;
    std::uint32_t chunk{0};
};

/// What the cells are laid out in: the mesh's bounds and a test for points inside it.
struct cell_space
{
    math::bbox bounds;
    /// The box the cells start from: the bounds with a margin, so no cell face lies on the mesh's own faces.
    math::bbox cell_box;
    const triangle_tree* tree{nullptr};
    /// Whether the mesh is closed, so the inside test means something.
    bool closed{true};
    float epsilon{1e-5f};
};

/**
 * @brief The cells @p recipe lays out over @p space, each clipped to its chunk's cell when the recipe has chunks. A
 * cell's chunk is its chunk cell's index among the chunk cells; a chunk cell outside the mesh gives no piece.
 */
auto make_cells(const cell_space& space, const destructible_recipe& recipe) -> std::vector<cell>;

/// Encodes a plane key: the kind of plane and two numbers that name it among planes of that kind.
auto make_plane_key(std::uint32_t kind, std::uint32_t a, std::uint32_t b) -> std::uint64_t;

} // namespace unravel::fracture
