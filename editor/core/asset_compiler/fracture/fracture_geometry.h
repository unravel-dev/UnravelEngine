#pragma once

#include <math/math.h>

#include <array>
#include <cstdint>
#include <vector>

namespace unravel::fracture
{

/// A deterministic random stream (splitmix64): the same seed gives the same numbers on every run.
class random_stream
{
public:
    explicit random_stream(std::uint64_t seed);

    auto next() -> std::uint64_t;
    /// A number in [0, 1).
    auto uniform() -> float;
    /// A number in [low, high).
    auto range(float low, float high) -> float;
    /// A number from the standard normal distribution.
    auto normal() -> float;

private:
    std::uint64_t state_{0};
};

/**
 * @brief A bounding volume tree over a triangle list, for overlap queries and inside tests. It counts every crossing
 * along a ray, which a closest-hit ray tracer does not report.
 */
class triangle_tree
{
public:
    /// Builds the tree over @p triangles (three indices into @p positions each). Both must outlive the tree.
    void build(const std::vector<math::vec3>& positions, const std::vector<std::array<std::uint32_t, 3>>& triangles);

    /// Appends to @p out the triangles whose bounds overlap @p bounds, touching included.
    void query(const math::bbox& bounds, std::vector<std::uint32_t>& out) const;

    /// Whether @p point is inside the closed surface the triangles make: three rays vote by crossing parity.
    auto contains(const math::vec3& point) const -> bool;

private:
    struct node
    {
        math::bbox bounds;
        /// The first child for an inner node; the first triangle (in order_) for a leaf.
        std::uint32_t first{0};
        /// The second child for an inner node.
        std::uint32_t second{0};
        /// Triangles in a leaf, 0 for an inner node.
        std::uint32_t count{0};
    };

    auto build_node(std::uint32_t begin, std::uint32_t end) -> std::uint32_t;
    auto count_crossings(const math::vec3& origin, const math::vec3& direction) const -> std::uint32_t;

    const std::vector<math::vec3>* positions_{nullptr};
    const std::vector<std::array<std::uint32_t, 3>>* triangles_{nullptr};
    std::vector<node> nodes_;
    std::vector<std::uint32_t> order_;
    std::vector<math::bbox> triangle_bounds_;
};

/// A plane of a cell: points with dot(normal, p) <= offset are inside.
struct cell_plane
{
    math::vec3 normal{0.0f, 1.0f, 0.0f};
    float offset{0.0f};
    /// Names the plane, so the cells on its two sides find each other: 0 for a plane that bounds the whole object.
    std::uint64_t key{0};
};

/// A face of a convex polyhedron: its corners, counter-clockwise about its outward normal, and its plane.
struct polyhedron_face
{
    std::vector<math::vec3> corners;
    cell_plane plane;
};

/// A convex polyhedron as its faces.
class convex_polyhedron
{
public:
    /// The box @p bounds. Its faces' planes have key 0.
    static auto from_box(const math::bbox& bounds) -> convex_polyhedron;

    /// Keeps the part inside @p plane; the face the cut opens takes the plane. Returns whether it cut anything off.
    auto clip(const cell_plane& plane, float epsilon) -> bool;

    auto faces() const -> const std::vector<polyhedron_face>&;
    auto empty() const -> bool;
    auto bounds() const -> math::bbox;
    /// The largest distance from @p point to a corner.
    auto max_distance(const math::vec3& point) const -> float;
    auto volume() const -> float;
    /// Whether @p point lies inside every face's plane, give or take @p epsilon.
    auto contains(const math::vec3& point, float epsilon) const -> bool;

private:
    std::vector<polyhedron_face> faces_;
};

/// A point of a polygon to triangulate: its place in the plane and the id it stands for.
struct polygon_point
{
    math::vec2 position{0.0f};
    std::uint32_t id{0};
};

/**
 * @brief Triangulates a polygon with holes by ear clipping. @p outer turns counter-clockwise, each hole clockwise.
 * Appends three ids per triangle to @p out, counter-clockwise. Returns false when the polygon could not be cut
 * completely (self-intersecting input); the triangles found so far stay in @p out.
 */
auto triangulate_polygon(const std::vector<polygon_point>& outer,
                         const std::vector<std::vector<polygon_point>>& holes,
                         std::vector<std::uint32_t>& out) -> bool;

/// Twice the signed area of a loop: positive when it turns counter-clockwise.
auto signed_area_2x(const std::vector<polygon_point>& loop) -> float;

/// Whether @p point lies inside @p loop (even-odd rule).
auto loop_contains(const std::vector<polygon_point>& loop, const math::vec2& point) -> bool;

/// The area and the area-weighted centroid of the overlap of two triangles in a plane, in either winding.
struct overlap_2d
{
    float area{0.0f};
    math::vec2 centroid{0.0f};
};
auto triangle_overlap(const std::array<math::vec2, 3>& a, const std::array<math::vec2, 3>& b) -> overlap_2d;

/// Two unit vectors that make a right-handed frame with @p normal: cross(u, v) == normal.
void plane_basis(const math::vec3& normal, math::vec3& u, math::vec3& v);

/// The axis of @p size's largest component, the first of equal ones.
auto largest_axis(const math::vec3& size) -> int;

} // namespace unravel::fracture
