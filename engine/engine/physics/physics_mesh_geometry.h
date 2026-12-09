#pragma once
#include <engine/engine_export.h>

#include <math/math.h>

#include <cstdint>
#include <functional>
#include <vector>

namespace unravel
{
class mesh;

/**
 * @struct physics_mesh_geometry
 * @brief One submesh of a collision mesh as an indexed triangle list, in the space of the body that holds the shape.
 */
struct physics_mesh_geometry
{
    std::vector<math::vec3> points;
    /// Three indices into points per triangle.
    std::vector<int32_t> indices;
    /// Whether the triangles turn clockwise about their outward normal: the cross product of (b - a) and (c - a)
    /// points into the mesh, not out of it. Decided from the authored vertex normals, a mirroring node included.
    bool clockwise{false};
};

/**
 * @brief Calls @p visitor once for each submesh of @p mesh_ref that holds a triangle, as the physics builds a mesh
 * shape from it: the submesh node's transform (relative to the model root) and @p center are baked into the points,
 * which keep only the vertices the submesh's triangles use. Reads the mesh's system copy of its vertices and indices;
 * a mesh without one visits nothing.
 *
 * The same geometry for every reader: a body's mesh collider, and the navigation mesh that agents walk on it.
 */
ENGINE_EXPORT void for_each_physics_mesh_geometry(mesh& mesh_ref,
                                                  const math::vec3& center,
                                                  const std::function<void(physics_mesh_geometry&)>& visitor);

} // namespace unravel
