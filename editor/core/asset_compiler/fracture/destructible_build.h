#pragma once

#include "fracture.h"

#include <engine/physics/destruction/destructible.h>

#include <string>

namespace unravel::fracture
{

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

/// Reads the model, cuts it by @p asset's recipe and fills the compiled part of @p asset. Any thread.
auto cut_destructible(mesh::load_data&& model, destructible& asset, std::string& error) -> bool;

} // namespace unravel::fracture
