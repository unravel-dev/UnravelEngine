#pragma once
#include <engine/engine_export.h>

#include <math/math.h>

#include <array>

namespace unravel
{
class camera;

/// A sphere as the shaders read it.
struct cluster_sphere
{
    float center[3] = {0.0f, 0.0f, 0.0f};
    float radius = 0.0f;
};

/**
 * @brief What decides the clusters a view draws (cluster_mesh): what it sees, and how large an error shows in it.
 *
 * Positions are offsets from the view origin of the camera that draws. MIRROR of ClusterShowsError in clusters/clusters.sh
 * and is_seen in clusters/cs_cluster_cull.eshader: the graphics card decides for each cluster, and the CPU for each chunk
 * of them.
 */
struct cluster_view
{
    /// Facing out: a point outside of one is outside the view.
    std::array<math::vec4, 6> planes{};
    math::vec3 eye{0.0f};
    /// The size of an error of one unit at a distance of one, in units of the largest error allowed. At any distance,
    /// for an orthographic view.
    float error_scale = 1.0f;
    /// Nothing counts as nearer than this. 0 for an orthographic view.
    float near_distance = 0.0f;

    /// The view of @p culling_cam, @p height pixels high, for a camera that draws around @p origin. An error shows once it
    /// is larger than @p allowed_pixels.
    ENGINE_EXPORT static auto make(const camera& culling_cam, const math::vec3& origin, float height, float allowed_pixels)
        -> cluster_view;

    /// Whether an error of @p error shows from a point at @p distance from the eye.
    auto shows_error_at(float distance, float error) const -> bool
    {
        return error * error_scale > (near_distance > 0.0f ? math::max(distance, near_distance) : 1.0f);
    }
    /// Whether an error of @p error, within the sphere at @p center of radius @p radius, shows.
    auto shows_error(const math::vec3& center, float radius, float error) const -> bool
    {
        return shows_error_at(math::distance(center, eye) - radius, error);
    }
    /// Whether the view sees any of the sphere at @p center of radius @p radius.
    auto sees(const math::vec3& center, float radius) const -> bool;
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
