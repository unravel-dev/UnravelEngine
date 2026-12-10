#pragma once

#include <box3d/collision.h>

namespace box3d
{

/**
 * @brief The Box3D hull of @p points, within Box3D's limits of faces and edges.
 *
 * It keeps as many vertices as Box3D takes. A hull that would be too large for that (a detailed mesh: the built-in
 * sphere's has hundreds of faces) is made again with fewer, down to the count that always fits. Box3D adds the
 * farthest point left at each step, so a smaller hull keeps the points that reach farthest and the shape keeps its
 * size. Null for points that enclose no volume. The caller destroys the hull with b3DestroyHull. Any thread.
 */
auto create_hull_within_limits(const b3Vec3* points, int count) -> b3HullData*;

/// Whether this thread is trying a hull that Box3D may refuse for its size: Box3D logs the refusal, which is expected
/// there, and a smaller hull follows.
auto is_trying_hull_within_limits() -> bool;

} // namespace box3d
