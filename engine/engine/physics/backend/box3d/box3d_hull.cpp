#include "box3d_hull.h"

#include <box3d/constants.h>

namespace box3d
{
namespace
{
/// The most vertices a hull may keep and still fit Box3D's limits whatever its shape: a hull of V vertices made of
/// triangles has 3V - 6 edges and 2V - 4 faces, and Box3D takes at most B3_MAX_HULL_EDGES edges and
/// B3_MAX_HULL_FACES faces.
constexpr int hull_vertices_within_limits = (B3_MAX_HULL_EDGES + 6) / 3;
static_assert(2 * hull_vertices_within_limits - 4 <= B3_MAX_HULL_FACES, "a hull within the edge limit fits the faces");
/// Fewer vertices than Box3D's most, tried before hull_vertices_within_limits: most detailed meshes fit with these.
constexpr int hull_vertices_reduced = 64;

/// Set while a hull is tried with more vertices than Box3D's limits may allow.
thread_local int hull_attempts_in_progress = 0;
} // namespace

auto create_hull_within_limits(const b3Vec3* points, int count) -> b3HullData*
{
    for(const int max_vertices : {int(B3_MAX_HULL_VERTICES), hull_vertices_reduced})
    {
        ++hull_attempts_in_progress;
        b3HullData* hull = b3CreateHull(points, count, max_vertices);
        --hull_attempts_in_progress;
        if(hull != nullptr)
        {
            return hull;
        }
    }
    return b3CreateHull(points, count, hull_vertices_within_limits);
}

auto is_trying_hull_within_limits() -> bool
{
    return hull_attempts_in_progress > 0;
}

} // namespace box3d
