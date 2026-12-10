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
 * @struct physics_hull
 * @brief A convex hull as the physics makes it: its corners and its faces, each face a loop of corner indices.
 */
struct physics_hull
{
    std::vector<math::vec3> points;
    /// Every face's corners, one face after another, by index in points.
    std::vector<uint8_t> face_corners;
    /// How many corners each face has, in the order of face_corners.
    std::vector<uint8_t> face_sizes;

    /// Whether it holds no hull: its points enclosed no volume.
    auto empty() const -> bool
    {
        return face_sizes.empty();
    }
};

/**
 * @brief The convex hull the physics makes of @p points: Box3D's hull within its limits of faces and edges, which keeps
 * the points that reach farthest when a detailed mesh's full hull would be too large. Empty for points that enclose no
 * volume. Any thread.
 */
ENGINE_EXPORT auto make_physics_hull(const std::vector<math::vec3>& points) -> physics_hull;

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

/**
 * @brief Calls @p visitor once for each submesh hull of @p mesh_ref, as a convex mesh shape builds it: the hull
 * (make_physics_hull) of the points for_each_physics_mesh_geometry gives each submesh. A submesh whose points enclose
 * no volume visits nothing.
 */
ENGINE_EXPORT void for_each_physics_mesh_hull(mesh& mesh_ref,
                                              const math::vec3& center,
                                              const std::function<void(const physics_hull&)>& visitor);

} // namespace unravel
