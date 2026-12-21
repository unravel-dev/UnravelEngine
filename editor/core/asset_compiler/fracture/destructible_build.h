#pragma once

#include "fracture.h"

#include <engine/physics/destruction/destructible.h>

#include <string>

namespace unravel::fracture
{

/// A chunk keeps its one hull while the hull holds at most this many times the volume of its pieces. A larger hull
/// fills an opening the pieces leave, such as a window, with collision nothing is drawn at.
constexpr float MAX_CHUNK_HULL_GROWTH = 1.5f;

/// Meters at the cut scale a GI part spans at most, unless it is one piece: a few voxels of the GI's finest global
/// distance field, so a hole lets through little more light than its own size.
constexpr float GI_PART_SIZE = 0.5f;
/// The most unsplit GI parts an object gets: each is a distance field and a set of cards, as is each larger part
/// made of them.
constexpr std::uint32_t MAX_GI_PARTS = 256;
/// The most GI cards a part gets, as a model's submesh.
constexpr std::uint32_t GI_PART_MAX_CARDS = 12;
/// Voxels a GI part's distance field has along its longest side, unless the model's own field is coarser.
constexpr float GI_PART_RESOLUTION = 8.0f;
/// Voxels a GI part's distance field has at least along its shortest side (a wall's thickness), so a large part keeps
/// light from leaking through.
constexpr float GI_PART_THICKNESS_VOXELS = 3.0f;

/**
 * @brief Reads the full-detail level of a compiled model as a mesh to cut: every submesh with its node transform
 * baked in, its material slot on each triangle. False, with @p error a sentence saying why, for a model that cannot be
 * cut: a skinned one, or one without triangles.
 */
auto read_source_mesh(mesh::load_data&& data, source_mesh& out, std::string& error) -> bool;

/**
 * @brief Fills the compiled part of @p out from @p cut: pieces grouped by chunk, bonds, Box3D hulls of every piece and
 * chunk, the compound of the piece hulls and the pieces mesh. @p source gives the material slots and their imported
 * materials. False, with @p error a sentence saying why, when the cut made no piece.
 */
auto build_destructible(const result& cut,
                        const source_mesh& source,
                        const std::vector<hpp::uuid>& default_material_uids,
                        destructible& out,
                        std::string& error) -> bool;

/// Reads the model, cuts it by @p asset's recipe into at most @p max_pieces pieces (cut_mesh_within; 0 keeps the
/// recipe's) and fills the compiled part of @p asset. Any thread.
auto cut_destructible(mesh::load_data&& model, destructible& asset, std::string& error, std::uint32_t max_pieces = 0)
    -> bool;

} // namespace unravel::fracture
