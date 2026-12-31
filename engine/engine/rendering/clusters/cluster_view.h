#pragma once
#include <engine/engine_export.h>

#include <math/math.h>

#include <array>
#include <cstdint>

namespace unravel
{
class camera;
enum class cull_type : std::uint32_t;

/// A sphere as the shaders read it.
struct cluster_sphere
{
    float center[3] = {0.0f, 0.0f, 0.0f};
    float radius = 0.0f;
};

/// The directions the triangles of a cluster face, a cone around @ref axis, as the shaders read it.
struct cluster_cone
{
    float axis[3] = {0.0f, 0.0f, 0.0f};
    /// The sine of the widest angle between a triangle's normal and the axis; 1 when no view sees the backs of all.
    float cutoff = 1.0f;
};

/**
 * @brief What decides the clusters a view draws (cluster_mesh): what it sees, and how large an error shows in it.
 *
 * Positions are offsets from the view origin of the camera that draws. MIRROR of ClusterShowsError in clusters/clusters.sh
 * and is_seen in clusters/cluster_cull.sh: the graphics card decides for each cluster, and the CPU for each chunk
 * of them.
 */
struct cluster_view
{
    /// Facing out: a point outside of one is outside the view.
    std::array<math::vec4, 6> planes{};
    /// Where the view looks from: its eye and 1, or for an orthographic view the direction to look back in and 0.
    math::vec4 viewpoint{0.0f, 0.0f, 0.0f, 1.0f};
    /// The size of an error of one unit at a distance of one, in units of the largest error allowed. At any distance,
    /// for an orthographic view.
    float error_scale = 1.0f;
    /// Nothing counts as nearer than this. 0 for an orthographic view.
    float near_distance = 0.0f;

    /// The view of @p culling_cam, @p height pixels high, for a camera that draws around @p origin. An error shows once it
    /// is larger than @p allowed_pixels.
    ENGINE_EXPORT static auto make(const camera& culling_cam, const math::vec3& origin, float height, float allowed_pixels)
        -> cluster_view;

    /**
     * @brief The view of a map that sees @p frustum, its values offsets from @p origin.
     * @param viewpoint cluster_view::viewpoint.
     * @param error_scale cluster_view::error_scale.
     * @param near_distance cluster_view::near_distance.
     */
    ENGINE_EXPORT static auto make(const math::frustum& frustum,
                                   const math::vec3& origin,
                                   const math::vec4& viewpoint,
                                   float error_scale,
                                   float near_distance) -> cluster_view;

    /// How far @p center is from the eye; means nothing for an orthographic view.
    auto get_distance(const math::vec3& center) const -> float
    {
        return math::distance(center, math::vec3(viewpoint));
    }
    /// Whether an error of @p error shows from a point at @p distance from the eye.
    auto shows_error_at(float distance, float error) const -> bool
    {
        return error * error_scale > (near_distance > 0.0f ? math::max(distance, near_distance) : 1.0f);
    }
    /// Whether an error of @p error, within the sphere at @p center of radius @p radius, shows.
    auto shows_error(const math::vec3& center, float radius, float error) const -> bool
    {
        return shows_error_at(get_distance(center) - radius, error);
    }
    /// Whether the view sees any of the sphere at @p center of radius @p radius.
    auto sees(const math::vec3& center, float radius) const -> bool;
};

/**
 * @brief Where a draw is looked at from, in the space of its mesh, to leave out the clusters that turn only culled sides
 *        there. In that space a scaled, skewed or mirrored draw needs no case of its own.
 *
 * MIRROR of ClusterFacesAway in clusters/clusters.sh.
 */
struct cluster_facing
{
    /// cluster_view::viewpoint in that space, negated for a draw that shows the backs of the mesh's triangles. All 0 for
    /// one that shows both sides, which leaves out nothing.
    math::vec4 viewpoint{0.0f};

    /// @param cull The faces the state of the draw at @p world culls (get_drawn_cull).
    ENGINE_EXPORT static auto make(const cluster_view& view, const math::mat4& world, cull_type cull) -> cluster_facing;

    /// Whether only culled sides can be seen of a cluster's triangles, which lie in @p bounds and face as @p cone says.
    auto is_away(const cluster_sphere& bounds, const cluster_cone& cone) const -> bool
    {
        const math::vec3 center(bounds.center[0], bounds.center[1], bounds.center[2]);
        const math::vec3 axis(cone.axis[0], cone.axis[1], cone.axis[2]);
        const math::vec3 look = center * viewpoint.w - math::vec3(viewpoint);
        return math::dot(look, axis) > cone.cutoff * math::length(look) + bounds.radius * math::abs(viewpoint.w);
    }
};

/// Where a mesh stands, for the spheres of its clusters.
struct cluster_placement
{
    /// To offsets from the view origin.
    math::mat4 world{1.0f};
    /// The most the matrix stretches a direction: what radii and errors grow by.
    float scale = 1.0f;

    ENGINE_EXPORT static auto make(const math::mat4& world, const math::vec3& origin) -> cluster_placement;

    auto get_center(const cluster_sphere& sphere) const -> math::vec3
    {
        return math::vec3(world * math::vec4(sphere.center[0], sphere.center[1], sphere.center[2], 1.0f));
    }
};

} // namespace unravel
