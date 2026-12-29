/*
 * Validation suite for the raytracing library's backends (engine/core/raytracing): the engine's own BVH on the math
 * library, and Embree in a build that has it. Every test runs on each backend the build has.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "raytracing backends"
 *
 * A bake must be able to run on any backend, so each must answer every query alike:
 *   - the closest hits a brute-force double-precision reference finds, at the same distances, on closed, overlapping
 *     and far-from-origin geometry, where triangles coincide or their boxes all overlap, and along the axes;
 *   - a triangle with a corner that is not finite changes no other hit;
 *   - no ray slips between two triangles that share an edge or a corner;
 *   - the skipped triangle and the t range are honoured;
 *   - a batch answers as its rays do one by one;
 *   - a region query lists every triangle whose bounds come within reach, each once;
 *   - the native tree, as exported for a GPU traversal, finds the reference's hits through its lanes and blocks;
 *   - the distance from a point to that tree's triangles is the one to the nearest of them.
 * The last test prints what each backend costs per ray, for comparing them.
 */

#include "../tests.h"
#include "soup_distance.h"

#include <math/vec4_lanes.h>
#include <raytracing/triangle_scene.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <numeric>
#include <random>
#include <string>
#include <vector>

using namespace unravel::test;

namespace
{

/// The backends this build has: always the native one, Embree when it is part of the build.
auto get_backends() -> std::vector<raytracing::backend>
{
    std::vector<raytracing::backend> available;
    for(const raytracing::backend kind : {raytracing::backend::embree, raytracing::backend::native})
    {
        if(raytracing::is_backend_available(kind))
        {
            available.push_back(kind);
        }
    }
    return available;
}

auto get_name(raytracing::backend value) -> std::string
{
    return std::string(raytracing::to_string(value));
}

/// A triangle soup and its bounds.
struct mesh
{
    std::vector<math::vec3> positions;
    std::vector<uint32_t> indices;
    math::vec3 min{std::numeric_limits<float>::max()};
    math::vec3 max{-std::numeric_limits<float>::max()};

    void add_triangle(const math::vec3& a, const math::vec3& b, const math::vec3& c)
    {
        for(const math::vec3& corner : {a, b, c})
        {
            indices.push_back(uint32_t(positions.size()));
            positions.push_back(corner);
            min = math::min(min, corner);
            max = math::max(max, corner);
        }
    }

    auto get_extent() const -> float
    {
        const math::vec3 size = max - min;
        return math::max(size.x, math::max(size.y, size.z));
    }

    /// The largest coordinate magnitude, which sets how finely float positions here can resolve anything.
    auto get_coordinate_scale() const -> float
    {
        const math::vec3 extreme = math::max(math::abs(min), math::abs(max));
        return math::max(1.0f, math::max(extreme.x, math::max(extreme.y, extreme.z)));
    }
};

/// A closed UV sphere with shared vertices, wound outward.
auto make_sphere(float radius, uint32_t rings, uint32_t sectors, const math::vec3& center) -> mesh
{
    constexpr float pi = 3.14159265358979323846f;
    mesh result;
    for(uint32_t r = 0; r <= rings; ++r)
    {
        const float theta = pi * float(r) / float(rings);
        for(uint32_t s = 0; s <= sectors; ++s)
        {
            const float phi = 2.0f * pi * float(s) / float(sectors);
            const math::vec3 position =
                center +
                radius * math::vec3(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
            result.positions.push_back(position);
            result.min = math::min(result.min, position);
            result.max = math::max(result.max, position);
        }
    }
    const uint32_t stride = sectors + 1;
    for(uint32_t r = 0; r < rings; ++r)
    {
        for(uint32_t s = 0; s < sectors; ++s)
        {
            const uint32_t i0 = r * stride + s;
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + stride + 1;
            const uint32_t i3 = i0 + stride;
            result.indices.insert(result.indices.end(), {i0, i2, i3, i0, i1, i2});
        }
    }
    return result;
}

/// Randomly placed, sized and oriented triangles, overlapping and crossing each other.
auto make_soup(uint32_t count, float extent, uint32_t seed) -> mesh
{
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> position(-extent, extent);
    std::uniform_real_distribution<float> offset(-0.15f * extent, 0.15f * extent);
    mesh result;
    for(uint32_t i = 0; i < count; ++i)
    {
        const math::vec3 a(position(random), position(random), position(random));
        const math::vec3 b = a + math::vec3(offset(random), offset(random), offset(random));
        const math::vec3 c = a + math::vec3(offset(random), offset(random), offset(random));
        result.add_triangle(a, b, c);
    }
    return result;
}

/// A flat grid of @p cells x @p cells quads at y = 0 from @p origin, two triangles each, sharing vertices.
auto make_grid(uint32_t cells, float cell_size, const math::vec3& origin) -> mesh
{
    mesh result;
    for(uint32_t z = 0; z <= cells; ++z)
    {
        for(uint32_t x = 0; x <= cells; ++x)
        {
            const math::vec3 position = origin + math::vec3(float(x) * cell_size, 0.0f, float(z) * cell_size);
            result.positions.push_back(position);
            result.min = math::min(result.min, position);
            result.max = math::max(result.max, position);
        }
    }
    const uint32_t stride = cells + 1;
    for(uint32_t z = 0; z < cells; ++z)
    {
        for(uint32_t x = 0; x < cells; ++x)
        {
            const uint32_t i0 = z * stride + x;
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + stride + 1;
            const uint32_t i3 = i0 + stride;
            // Alternate the diagonal, so edges run three ways through the grid.
            if((x + z) % 2 == 0)
            {
                result.indices.insert(result.indices.end(), {i0, i1, i2, i0, i2, i3});
            }
            else
            {
                result.indices.insert(result.indices.end(), {i0, i1, i3, i1, i2, i3});
            }
        }
    }
    return result;
}

auto make_random_direction(std::mt19937& random) -> math::vec3
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const float z = 2.0f * unit(random) - 1.0f;
    const float phi = 6.28318530718f * unit(random);
    const float radius = std::sqrt(math::max(0.0f, 1.0f - z * z));
    return math::vec3(radius * std::cos(phi), radius * std::sin(phi), z);
}

/// The same triangle @p count times: no split tells the copies apart.
auto make_copies(uint32_t count) -> mesh
{
    mesh result;
    const math::vec3 a(-1.0f, -0.8f, 0.1f);
    const math::vec3 b(1.0f, -0.6f, -0.2f);
    const math::vec3 c(0.1f, 1.0f, 0.3f);
    for(uint32_t i = 0; i < count; ++i)
    {
        result.add_triangle(a, b, c);
    }
    return result;
}

/// Long slivers in random directions through a common middle, whose boxes all overlap: only cutting them helps a tree.
auto make_slivers(uint32_t count, float length, uint32_t seed) -> mesh
{
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> offset(-0.05f * length, 0.05f * length);
    mesh result;
    for(uint32_t i = 0; i < count; ++i)
    {
        const math::vec3 middle(offset(random), offset(random), offset(random));
        const math::vec3 along = 0.5f * length * make_random_direction(random);
        const math::vec3 across = 0.1f * math::vec3(offset(random), offset(random), offset(random));
        result.add_triangle(middle - along, middle + along, middle + across);
    }
    return result;
}

auto merge(const mesh& first, const mesh& second) -> mesh
{
    mesh result = first;
    const uint32_t base = uint32_t(result.positions.size());
    result.positions.insert(result.positions.end(), second.positions.begin(), second.positions.end());
    for(const uint32_t index : second.indices)
    {
        result.indices.push_back(base + index);
    }
    result.min = math::min(first.min, second.min);
    result.max = math::max(first.max, second.max);
    return result;
}

/// Random rays starting in and around a mesh's bounds, each ending somewhere between a fifth of the mesh and twice it.
auto make_random_rays(const mesh& geometry, uint32_t count, uint32_t seed) -> std::vector<raytracing::ray>
{
    std::mt19937 random(seed);
    const math::vec3 center = 0.5f * (geometry.min + geometry.max);
    // Flat geometry still gets a slab of origins on both sides, not a sheet of origins on the surface itself.
    const math::vec3 half = 0.75f * (geometry.max - geometry.min) + math::vec3(0.1f * geometry.get_extent());
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    std::uniform_real_distribution<float> length(0.2f, 2.0f);
    std::vector<raytracing::ray> rays(count);
    for(raytracing::ray& ray : rays)
    {
        ray.origin = center + half * math::vec3(unit(random), unit(random), unit(random));
        ray.direction = make_random_direction(random);
        ray.t_near = 0.0f;
        ray.t_far = length(random) * geometry.get_extent();
    }
    return rays;
}

/// Compares two backends' answers to the same rays.
struct hit_comparison
{
    uint32_t rays = 0;
    uint32_t hits = 0;
    uint32_t hit_mismatches = 0;
    ///< Of the hit mismatches: the hit lies within rounding distance of the ray's ends or of its triangle's edges.
    uint32_t rounding_mismatches = 0;
    uint32_t distance_mismatches = 0;
    uint32_t other_triangle_at_same_distance = 0;
    float worst_distance_difference = 0.0f;
};

/// Distance from @p point to the line through @p start and @p end.
auto get_distance_to_line(const math::dvec3& point, const math::dvec3& start, const math::dvec3& end) -> double
{
    const math::dvec3 edge = end - start;
    const double length = math::length(edge);
    return length > 0.0 ? math::length(math::cross(edge, point - start)) / length : math::length(point - start);
}

/**
 * @brief Whether float rounding alone can decide if @p ray hits where @p hit says: the hit lies within @p tolerance of
 *        the ray's start or end, or of an edge of the triangle hit.
 */
auto is_decided_by_rounding(const mesh& geometry,
                            const raytracing::ray& ray,
                            const raytracing::ray_hit& hit,
                            float tolerance) -> bool
{
    if(hit.t - ray.t_near < tolerance || ray.t_far - hit.t < tolerance)
    {
        return true;
    }
    const math::dvec3 point = math::dvec3(ray.origin) + double(hit.t) * math::dvec3(ray.direction);
    const math::dvec3 a(geometry.positions[geometry.indices[hit.triangle * 3 + 0]]);
    const math::dvec3 b(geometry.positions[geometry.indices[hit.triangle * 3 + 1]]);
    const math::dvec3 c(geometry.positions[geometry.indices[hit.triangle * 3 + 2]]);
    const double nearest_edge = std::min(
        {get_distance_to_line(point, a, b), get_distance_to_line(point, b, c), get_distance_to_line(point, c, a)});
    return nearest_edge < double(tolerance);
}

void compare_hits(const mesh& geometry,
                  const raytracing::ray& ray,
                  const raytracing::ray_hit& a,
                  const raytracing::ray_hit& b,
                  float tolerance,
                  hit_comparison& out)
{
    ++out.rays;
    if(a.is_hit != b.is_hit)
    {
        ++out.hit_mismatches;
        out.rounding_mismatches += is_decided_by_rounding(geometry, ray, a.is_hit ? a : b, tolerance) ? 1u : 0u;
        return;
    }
    if(!a.is_hit)
    {
        return;
    }
    ++out.hits;
    const float difference = std::fabs(a.t - b.t);
    out.worst_distance_difference = math::max(out.worst_distance_difference, difference);
    if(difference > tolerance)
    {
        ++out.distance_mismatches;
        return;
    }
    out.other_triangle_at_same_distance += a.triangle != b.triangle ? 1u : 0u;
}

/// The closest hit by testing every triangle in double precision (Moeller-Trumbore): what the backends are held to.
auto intersect_by_brute_force(const mesh& geometry, const raytracing::ray& ray) -> raytracing::ray_hit
{
    const math::dvec3 origin(ray.origin);
    const math::dvec3 direction(ray.direction);
    double best_t = double(ray.t_far);
    raytracing::ray_hit best;
    best.t = ray.t_far;
    for(uint32_t triangle = 0; triangle < uint32_t(geometry.indices.size() / 3); ++triangle)
    {
        const math::dvec3 a(geometry.positions[geometry.indices[triangle * 3 + 0]]);
        const math::dvec3 edge_ab = math::dvec3(geometry.positions[geometry.indices[triangle * 3 + 1]]) - a;
        const math::dvec3 edge_ac = math::dvec3(geometry.positions[geometry.indices[triangle * 3 + 2]]) - a;
        const math::dvec3 p = math::cross(direction, edge_ac);
        const double determinant = math::dot(edge_ab, p);
        if(determinant == 0.0)
        {
            continue;
        }
        const math::dvec3 to_origin = origin - a;
        const math::dvec3 q = math::cross(to_origin, edge_ab);
        const double u = math::dot(to_origin, p) / determinant;
        const double v = math::dot(direction, q) / determinant;
        const double distance = math::dot(edge_ac, q) / determinant;
        if(u < 0.0 || v < 0.0 || u + v > 1.0 || distance < double(ray.t_near) || distance > best_t)
        {
            continue;
        }
        best_t = distance;
        best.t = float(distance);
        best.triangle = triangle;
        best.is_hit = true;
    }
    return best;
}

/// Holds every backend to the closest hits of @p rays by brute force; @p name says what the rays meet.
void check_against_brute_force(const std::string& name, const mesh& geometry, const std::vector<raytracing::ray>& rays)
{
    std::vector<raytracing::ray_hit> expected(rays.size());
    std::transform(rays.begin(),
                   rays.end(),
                   expected.begin(),
                   [&](const raytracing::ray& ray)
                   {
                       return intersect_by_brute_force(geometry, ray);
                   });
    // Distances agree to a few float steps of the coordinates involved.
    const float tolerance = 1e-5f * geometry.get_coordinate_scale();
    constexpr uint32_t no_skip = raytracing::triangle_scene::invalid_triangle;
    for(const raytracing::backend kind : get_backends())
    {
        const std::string label = name + ", " + get_name(kind);
        raytracing::triangle_scene scene;
        check(scene.build(geometry.positions, geometry.indices, kind), label + ": the scene builds");
        hit_comparison comparison;
        for(size_t i = 0; i < rays.size(); ++i)
        {
            const raytracing::ray& ray = rays[i];
            compare_hits(geometry,
                         ray,
                         expected[i],
                         scene.intersect(ray.origin, ray.direction, ray.t_near, no_skip, ray.t_far),
                         tolerance,
                         comparison);
        }
        std::printf("  %s: %u rays, %u hits, hit/miss differs %u (%u within rounding of an edge or a ray end), "
                    "distance differs %u (worst %.2e), other triangle at the same distance %u\n",
                    label.c_str(),
                    comparison.rays,
                    comparison.hits,
                    comparison.hit_mismatches,
                    comparison.rounding_mismatches,
                    comparison.distance_mismatches,
                    double(comparison.worst_distance_difference),
                    comparison.other_triangle_at_same_distance);
        check(comparison.hits > comparison.rays / 10, label + ": the rays meaningfully hit");
        check(comparison.hit_mismatches == comparison.rounding_mismatches,
              label + ": every hit and miss that rounding does not decide matches the reference");
        check(comparison.distance_mismatches == 0, label + ": every distance matches the reference");
    }
}

void test_closest_hits_match_brute_force()
{
    std::printf("test_closest_hits_match_brute_force\n");
    struct fixture
    {
        const char* name = "";
        mesh geometry;
    };
    const std::array<fixture, 6> fixtures = {{
        {"sphere", make_sphere(1.0f, 40, 60, math::vec3(0.0f))},
        {"overlapping soup", make_soup(3000, 1.0f, 7u)},
        {"coincident triangles in a sphere", merge(make_copies(300), make_sphere(1.3f, 12, 18, math::vec3(0.0f)))},
        {"crossing slivers in a sphere",
         merge(make_slivers(400, 4.0f, 3u), make_sphere(1.8f, 12, 18, math::vec3(0.0f)))},
        {"sphere far from the origin", make_sphere(2.0f, 40, 60, math::vec3(1500.0f, -800.0f, 1200.0f))},
        {"grid far from the origin", make_grid(48, 0.37f, math::vec3(-900.0f, 310.0f, 2400.0f))},
    }};
    for(const fixture& f : fixtures)
    {
        check_against_brute_force(f.name, f.geometry, make_random_rays(f.geometry, 8000, 11u));
    }
}

/// Rays along the axes, whose other two components are a zero of either sign: a box test divides by those.
void test_axis_parallel_rays_match_brute_force()
{
    std::printf("test_axis_parallel_rays_match_brute_force\n");
    const mesh geometry = merge(make_sphere(1.0f, 24, 36, math::vec3(0.0f)), make_grid(16, 0.25f, math::vec3(-2.0f)));
    std::vector<raytracing::ray> rays = make_random_rays(geometry, 6000, 23u);
    for(size_t i = 0; i < rays.size(); ++i)
    {
        const uint32_t axis = uint32_t(i % 3);
        const float zero = (i / 3) % 2 == 0 ? 0.0f : -0.0f;
        const float length = (i / 6) % 2 == 0 ? 1.0f : -1.0f;
        rays[i].direction = math::vec3(zero);
        rays[i].direction[axis] = length;
        // From in and around the sphere, which is at the origin: such rays spread too little to find it from afar.
        rays[i].origin *= 0.4f;
        rays[i].t_far = 2.0f * geometry.get_extent();
    }
    check_against_brute_force("rays along the axes", geometry, rays);
}

/// Coordinates whose squares, and so the surfaces a tree is built by, are past all floats: it still holds every triangle.
void test_huge_coordinates_build()
{
    std::printf("test_huge_coordinates_build\n");
    mesh geometry = make_soup(500, 1.0f, 5u);
    for(math::vec3& position : geometry.positions)
    {
        position *= 1e25f;
    }
    raytracing::triangle_scene scene;
    check(scene.build(geometry.positions, geometry.indices, raytracing::backend::native), "the scene builds");
    raytracing::gpu_tree tree;
    check(scene.export_gpu_tree(tree), "the tree exports");
    std::vector<uint32_t> found = tree.block_triangles;
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    check(found.size() == geometry.indices.size() / 3, "the tree holds every triangle");
}

/// Triangles with a corner that is not finite are no part of a scene and spoil nothing around them.
void test_broken_triangles_are_left_out()
{
    std::printf("test_broken_triangles_are_left_out\n");
    const mesh whole = make_sphere(1.0f, 24, 36, math::vec3(0.0f));
    mesh broken = whole;
    const uint32_t first_corner = uint32_t(broken.positions.size());
    const float infinity = std::numeric_limits<float>::infinity();
    const float not_a_number = std::numeric_limits<float>::quiet_NaN();
    broken.positions.insert(broken.positions.end(),
                            {math::vec3(0.0f), math::vec3(1.0f, 0.0f, 0.0f), math::vec3(infinity, 0.0f, 0.0f),
                             math::vec3(0.0f, -infinity, 0.0f), math::vec3(0.0f, 0.0f, not_a_number)});
    for(uint32_t corner = 2; corner < 5; ++corner)
    {
        broken.indices.insert(broken.indices.end(), {first_corner, first_corner + 1, first_corner + corner});
    }
    raytracing::triangle_scene expected;
    raytracing::triangle_scene scene;
    check(expected.build(whole.positions, whole.indices, raytracing::backend::native), "the whole mesh builds");
    check(scene.build(broken.positions, broken.indices, raytracing::backend::native), "the broken mesh builds");
    uint32_t differences = 0;
    for(const raytracing::ray& ray : make_random_rays(whole, 4000, 29u))
    {
        const raytracing::ray_hit reference = expected.intersect(ray.origin, ray.direction, ray.t_near);
        const raytracing::ray_hit hit = scene.intersect(ray.origin, ray.direction, ray.t_near);
        differences += hit.is_hit != reference.is_hit || hit.t != reference.t ? 1u : 0u;
    }
    check(differences == 0, "every ray hits as without the broken triangles");

    raytracing::triangle_scene nothing;
    const std::vector<uint32_t> only_broken(broken.indices.end() - 9, broken.indices.end());
    check(nothing.build(broken.positions, only_broken, raytracing::backend::native),
          "a mesh of nothing but broken triangles builds");
    check(!nothing.intersect(math::vec3(0.0f, 0.0f, 5.0f), math::vec3(0.0f, 0.0f, -1.0f), 0.0f).is_hit,
          "nothing in it is hit");
}

/// The comparison every box and triangle test goes by, lane by lane.
void test_lane_masks()
{
    std::printf("test_lane_masks\n");
    const float not_a_number = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();
    const std::array<float, 7> values = {-infinity, -1.0f, -0.0f, 0.0f, 1.0f, infinity, not_a_number};
    bool is_right = true;
    for(size_t i = 0; i < values.size() * values.size(); ++i)
    {
        // Each lane a pair of its own, so a mask with its lanes swapped fails too.
        std::array<float, 4> low;
        std::array<float, 4> high;
        uint32_t expected = 0;
        for(size_t lane = 0; lane < 4; ++lane)
        {
            const size_t pair = (i + lane * 11) % (values.size() * values.size());
            low[lane] = values[pair / values.size()];
            high[lane] = values[pair % values.size()];
            expected |= (low[lane] <= high[lane] ? 1u : 0u) << lane;
        }
        const math::vec4 low_lanes(low[0], low[1], low[2], low[3]);
        const math::vec4 high_lanes(high[0], high[1], high[2], high[3]);
        is_right = is_right && math::get_less_equal_mask(low_lanes, high_lanes) == expected;
    }
    check(is_right, "a mask has the bit of each lane whose first value is at most its second");
    const std::array<float, 4> lanes = math::get_lanes(math::vec4(1.0f, 2.0f, 3.0f, 4.0f));
    check(lanes[0] == 1.0f && lanes[1] == 2.0f && lanes[2] == 3.0f && lanes[3] == 4.0f, "lanes come out in order");
}

/// Whether @p ray enters the box of @p lane of node @p node of @p tree within its range (a slab test in double).
auto enters_box(const math::bbox& box, const raytracing::ray& ray, double t_far) -> bool
{
    double enter = double(ray.t_near);
    double leave = t_far;
    for(uint32_t axis = 0; axis < 3; ++axis)
    {
        const double minimum = double(box.min[axis]);
        const double maximum = double(box.max[axis]);
        if(minimum > maximum)
        {
            return false;
        }
        const double origin = double(ray.origin[axis]);
        const double direction = double(ray.direction[axis]);
        if(direction == 0.0)
        {
            if(origin < minimum || origin > maximum)
            {
                return false;
            }
            continue;
        }
        const double t0 = (minimum - origin) / direction;
        const double t1 = (maximum - origin) / direction;
        enter = std::max(enter, std::min(t0, t1));
        leave = std::min(leave, std::max(t0, t1));
    }
    return enter <= leave;
}

/// Whether @p ray enters lane @p lane of @p tree's node @p node before @p t_far.
auto enters_child(const raytracing::gpu_tree& tree, uint32_t node, uint32_t lane, const raytracing::ray& ray, double t_far)
    -> bool
{
    math::bbox box;
    for(uint32_t axis = 0; axis < 3; ++axis)
    {
        box.min[axis] = tree.node_bounds[node * raytracing::gpu_tree::bounds_rows + 2 * axis + 0][lane];
        box.max[axis] = tree.node_bounds[node * raytracing::gpu_tree::bounds_rows + 2 * axis + 1][lane];
    }
    return enters_box(box, ray, t_far);
}

/// The closest hit found by walking @p tree as a GPU traversal does: the nodes' lanes and child words, the blocks'
/// triangles, each tested in double against @p geometry. Also counts in @p bad_corners the block lanes whose corner
/// rows are not the corners of the triangle they name.
auto walk_gpu_tree(const raytracing::gpu_tree& tree, const mesh& geometry, const raytracing::ray& ray, uint32_t& bad_corners)
    -> raytracing::ray_hit
{
    raytracing::ray_hit best;
    best.t = ray.t_far;
    if(tree.node_children.empty())
    {
        return best;
    }
    mesh single;
    std::vector<uint32_t> stack = {0u};
    while(!stack.empty())
    {
        const uint32_t child = stack.back();
        stack.pop_back();
        const uint32_t blocks = raytracing::gpu_tree::get_leaf_blocks(child);
        const uint32_t index = raytracing::gpu_tree::get_child_index(child);
        if(blocks == 0)
        {
            for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
            {
                const uint32_t next = tree.node_children[index * raytracing::gpu_tree::lanes + lane];
                if(next != raytracing::gpu_tree::empty_child && enters_child(tree, index, lane, ray, double(best.t)))
                {
                    stack.push_back(next);
                }
            }
            continue;
        }
        for(uint32_t block = index; block < index + blocks; ++block)
        {
            for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
            {
                const uint32_t triangle = tree.block_triangles[block * raytracing::gpu_tree::lanes + lane];
                for(uint32_t corner = 0; corner < 3; ++corner)
                {
                    const math::vec3& position = geometry.positions[geometry.indices[triangle * 3 + corner]];
                    for(uint32_t axis = 0; axis < 3; ++axis)
                    {
                        const float row =
                            tree.block_corners[block * raytracing::gpu_tree::corner_rows + corner * 3 + axis][lane];
                        bad_corners += row != position[axis] ? 1u : 0u;
                    }
                }
                single.positions.clear();
                single.indices.clear();
                single.add_triangle(geometry.positions[geometry.indices[triangle * 3 + 0]],
                                    geometry.positions[geometry.indices[triangle * 3 + 1]],
                                    geometry.positions[geometry.indices[triangle * 3 + 2]]);
                raytracing::ray limited = ray;
                limited.t_far = best.t;
                const raytracing::ray_hit hit = intersect_by_brute_force(single, limited);
                if(hit.is_hit && hit.t < best.t)
                {
                    best = hit;
                    best.triangle = triangle;
                }
            }
        }
    }
    return best;
}

/// The native backend's tree, as exported for the GPU, finds the closest hits the brute-force reference finds, and its
/// blocks hold the corners of the triangles they name.
void test_gpu_tree_matches_brute_force()
{
    std::printf("test_gpu_tree_matches_brute_force\n");
    struct fixture
    {
        const char* name = "";
        mesh geometry;
    };
    const std::array<fixture, 3> fixtures = {{
        {"sphere", make_sphere(1.0f, 24, 36, math::vec3(0.0f))},
        {"overlapping soup", make_soup(1500, 1.0f, 5u)},
        {"grid far from the origin", make_grid(32, 0.37f, math::vec3(-900.0f, 310.0f, 2400.0f))},
    }};
    for(const fixture& f : fixtures)
    {
        raytracing::triangle_scene scene;
        check(scene.build(f.geometry.positions, f.geometry.indices, raytracing::backend::native),
              std::string(f.name) + ": the scene builds");
        raytracing::gpu_tree tree;
        check(scene.export_gpu_tree(tree), std::string(f.name) + ": the tree exports");
        const uint32_t nodes = uint32_t(tree.node_children.size() / raytracing::gpu_tree::lanes);
        const uint32_t blocks = uint32_t(tree.block_triangles.size() / raytracing::gpu_tree::lanes);
        check(nodes > 0 && tree.node_bounds.size() == size_t(nodes) * raytracing::gpu_tree::bounds_rows,
              std::string(f.name) + ": six bound rows per node");
        check(blocks > 0 && tree.block_corners.size() == size_t(blocks) * raytracing::gpu_tree::corner_rows,
              std::string(f.name) + ": nine corner rows per block");
        const std::vector<raytracing::ray> rays = make_random_rays(f.geometry, 3000, 17u);
        const float tolerance = 1e-5f * f.geometry.get_coordinate_scale();
        hit_comparison comparison;
        uint32_t bad_corners = 0;
        for(const raytracing::ray& ray : rays)
        {
            compare_hits(f.geometry,
                         ray,
                         intersect_by_brute_force(f.geometry, ray),
                         walk_gpu_tree(tree, f.geometry, ray, bad_corners),
                         tolerance,
                         comparison);
        }
        std::printf("  %s: %u nodes, %u blocks, %u rays, %u hits, hit/miss differs %u, distance differs %u\n",
                    f.name,
                    nodes,
                    blocks,
                    comparison.rays,
                    comparison.hits,
                    comparison.hit_mismatches,
                    comparison.distance_mismatches);
        check(comparison.hits > comparison.rays / 10, std::string(f.name) + ": the rays meaningfully hit");
        check(comparison.hit_mismatches == 0, std::string(f.name) + ": every hit and miss matches the reference");
        check(comparison.distance_mismatches == 0, std::string(f.name) + ": every distance matches the reference");
        check(bad_corners == 0, std::string(f.name) + ": every block lane holds its triangle's corners");
    }
    raytracing::triangle_scene empty;
    raytracing::gpu_tree tree;
    check(!empty.export_gpu_tree(tree), "a scene that was never built exports no tree");
}

void test_tree_distance_matches_brute_force()
{
    std::printf("test_tree_distance_matches_brute_force\n");
    struct fixture
    {
        const char* name;
        mesh geometry;
    };
    const std::array<fixture, 3> fixtures = {{
        {"sphere", make_sphere(1.0f, 24, 36, math::vec3(0.0f))},
        {"overlapping soup", make_soup(1500, 1.0f, 5u)},
        {"flat grid", make_grid(16, 0.37f, math::vec3(3.0f, 1.0f, -2.0f))},
    }};
    std::mt19937 random(23u);
    std::uniform_real_distribution<float> share(-0.5f, 1.5f);
    for(const fixture& f : fixtures)
    {
        raytracing::triangle_scene scene;
        raytracing::gpu_tree tree;
        require(scene.build(f.geometry.positions, f.geometry.indices, raytracing::backend::native) && scene.export_gpu_tree(tree),
                std::string(f.name) + ": the tree exports");
        uint32_t wrong = 0;
        uint32_t wrong_early = 0;
        for(uint32_t index = 0; index < 1000; ++index)
        {
            const math::vec3 along(share(random), share(random), share(random));
            const math::vec3 point = f.geometry.min + (f.geometry.max - f.geometry.min + 0.2f) * along;
            const float nearest = get_soup_distance(f.geometry.positions, f.geometry.indices, point);
            wrong += std::abs(raytracing::get_distance(tree, point) - nearest) < 1e-5f ? 0u : 1u;
            // Told that half or twice the distance is enough, it still says which side of that the nearest triangle is on.
            const float near_enough = raytracing::get_distance(tree, point, nearest * 0.5f);
            const float far_enough = raytracing::get_distance(tree, point, nearest * 2.0f);
            wrong_early += std::abs(near_enough - nearest) < 1e-5f && far_enough <= nearest * 2.0f + 1e-5f &&
                                   far_enough >= nearest - 1e-5f
                               ? 0u
                               : 1u;
        }
        check_eq(wrong, 0, std::string(f.name) + ": every distance is the one to the nearest triangle");
        check_eq(wrong_early, 0, std::string(f.name) + ": a distance that is enough ends the search on the right side of it");
    }
    check(std::isinf(raytracing::get_distance({}, math::vec3(0.0f))), "a tree of no triangles is nowhere near");
}

/// The leaves of @p tree that @p ray reaches before its far end, sorted: every lane it enters, down to the leaves, as a
/// GPU traversal of a top-level tree finds its instances. Counts in @p bad_leaves the leaves that are not one block.
auto walk_gpu_box_tree(const raytracing::gpu_tree& tree, const raytracing::ray& ray, uint32_t& bad_leaves) -> std::vector<uint32_t>
{
    std::vector<uint32_t> reached;
    std::vector<uint32_t> stack = {0u};
    while(!stack.empty())
    {
        const uint32_t node = stack.back();
        stack.pop_back();
        for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
        {
            const uint32_t child = tree.node_children[node * raytracing::gpu_tree::lanes + lane];
            if(child == raytracing::gpu_tree::empty_child || !enters_child(tree, node, lane, ray, double(ray.t_far)))
            {
                continue;
            }
            if(raytracing::gpu_tree::get_leaf_blocks(child) == 0)
            {
                stack.push_back(raytracing::gpu_tree::get_child_index(child));
                continue;
            }
            bad_leaves += raytracing::gpu_tree::get_leaf_blocks(child) == 1 ? 0u : 1u;
            reached.push_back(raytracing::gpu_tree::get_child_index(child));
        }
    }
    std::sort(reached.begin(), reached.end());
    return reached;
}

void test_gpu_box_tree_matches_brute_force()
{
    std::printf("test_gpu_box_tree_matches_brute_force\n");
    std::mt19937 random(23u);
    std::uniform_real_distribution<float> position(-50.0f, 50.0f);
    std::uniform_real_distribution<float> extent(0.1f, 6.0f);
    std::uniform_real_distribution<float> reach(10.0f, 200.0f);
    for(const uint32_t count : {0u, 1u, 3u, 4u, 5u, 17u, 300u})
    {
        const std::string name = std::to_string(count) + " boxes";
        std::vector<math::bbox> boxes(count);
        for(math::bbox& box : boxes)
        {
            const math::vec3 center(position(random), position(random), position(random));
            const math::vec3 half(extent(random), extent(random), extent(random));
            box = math::bbox(center - half, center + half);
        }
        const raytracing::gpu_tree tree = raytracing::build_gpu_box_tree(boxes);
        const uint32_t nodes = uint32_t(tree.node_children.size() / raytracing::gpu_tree::lanes);
        check(nodes > 0 && tree.node_bounds.size() == size_t(nodes) * raytracing::gpu_tree::bounds_rows &&
                  tree.block_corners.empty() && tree.block_triangles.empty(),
              name + ": a root, six bound rows per node and no blocks");

        // Each box is the leaf of one lane, whose bounds are the box's.
        std::vector<uint32_t> leaves;
        uint32_t bad_bounds = 0;
        for(uint32_t node = 0; node < nodes; ++node)
        {
            for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
            {
                const uint32_t child = tree.node_children[node * raytracing::gpu_tree::lanes + lane];
                if(child == raytracing::gpu_tree::empty_child || raytracing::gpu_tree::get_leaf_blocks(child) == 0)
                {
                    continue;
                }
                const uint32_t box = raytracing::gpu_tree::get_child_index(child);
                leaves.push_back(box);
                for(uint32_t axis = 0; axis < 3 && box < count; ++axis)
                {
                    bad_bounds += tree.node_bounds[node * raytracing::gpu_tree::bounds_rows + 2 * axis + 0][lane] != boxes[box].min[axis] ? 1u : 0u;
                    bad_bounds += tree.node_bounds[node * raytracing::gpu_tree::bounds_rows + 2 * axis + 1][lane] != boxes[box].max[axis] ? 1u : 0u;
                }
            }
        }
        std::sort(leaves.begin(), leaves.end());
        std::vector<uint32_t> every_box(count);
        std::iota(every_box.begin(), every_box.end(), 0u);
        check(leaves == every_box, name + ": each box is the leaf of exactly one lane");
        check(bad_bounds == 0, name + ": a leaf lane's bounds are its box");

        uint32_t mismatches = 0;
        uint32_t reached = 0;
        uint32_t bad_leaves = 0;
        for(uint32_t i = 0; i < 500; ++i)
        {
            // Half the rays aim at a box, so a few boxes are entered too.
            raytracing::ray ray;
            ray.origin = math::vec3(position(random), position(random), position(random)) * 1.4f;
            ray.direction = make_random_direction(random);
            ray.t_far = reach(random);
            if(count > 0 && i % 2 == 0)
            {
                const math::vec3 target = boxes[random() % count].get_center();
                ray.direction = math::normalize(target - ray.origin);
                ray.t_far = math::distance(target, ray.origin) * 1.5f;
            }
            std::vector<uint32_t> entered;
            for(uint32_t box = 0; box < count; ++box)
            {
                if(enters_box(boxes[box], ray, double(ray.t_far)))
                {
                    entered.push_back(box);
                }
            }
            reached += uint32_t(entered.size());
            mismatches += walk_gpu_box_tree(tree, ray, bad_leaves) == entered ? 0u : 1u;
        }
        std::printf("  %s: %u nodes, 500 rays, %u boxes entered, %u rays reach other boxes\n", name.c_str(), nodes, reached, mismatches);
        check(count == 0 || reached >= 250, name + ": the rays meaningfully enter boxes");
        check(mismatches == 0, name + ": every ray reaches the boxes it enters, and only those");
        check(bad_leaves == 0, name + ": every leaf is one box");
    }
}

void test_shared_edges_are_watertight()
{
    std::printf("test_shared_edges_are_watertight\n");
    // Corners on multiples of a quarter are exact in float, and so are rays aimed at them along integer directions:
    // each ray passes exactly through a grid vertex or the middle of a grid edge.
    constexpr uint32_t cells = 12;
    constexpr float cell = 0.25f;
    const math::vec3 origin(-1.5f, 0.0f, -1.5f);
    const mesh grid = make_grid(cells, cell, origin);
    const std::array<math::vec3, 5> directions = {math::vec3(0.0f, -1.0f, 0.0f),
                                                  math::vec3(1.0f, -1.0f, 0.0f),
                                                  math::vec3(0.0f, -1.0f, -1.0f),
                                                  math::vec3(-1.0f, -2.0f, 1.0f),
                                                  math::vec3(2.0f, -1.0f, 1.0f)};
    std::vector<math::vec3> targets;
    for(uint32_t z = 1; z < cells * 2; ++z)
    {
        for(uint32_t x = 1; x < cells * 2; ++x)
        {
            // Every half-cell point: vertices, edge middles, and quad centres on the diagonals.
            targets.push_back(origin + math::vec3(float(x) * 0.5f * cell, 0.0f, float(z) * 0.5f * cell));
        }
    }
    for(const raytracing::backend kind : get_backends())
    {
        raytracing::triangle_scene scene;
        check(scene.build(grid.positions, grid.indices, kind), get_name(kind) + ": the grid builds");
        uint32_t rays = 0;
        uint32_t misses = 0;
        uint32_t wrong_distance = 0;
        for(const math::vec3& direction : directions)
        {
            for(const math::vec3& target : targets)
            {
                // Starts one direction length above the target, so the hit is at t = 1 exactly.
                const raytracing::ray_hit hit = scene.intersect(target - direction, direction, 0.0f);
                ++rays;
                misses += hit.is_hit ? 0u : 1u;
                wrong_distance += hit.is_hit && std::fabs(hit.t - 1.0f) > 1e-6f ? 1u : 0u;
            }
        }
        std::printf("  %s: %u rays through vertices and edges, %u missed, %u at the wrong distance\n",
                    get_name(kind).c_str(),
                    rays,
                    misses,
                    wrong_distance);
        check(misses == 0, get_name(kind) + ": no ray slips between triangles sharing an edge or a corner");
        check(wrong_distance == 0, get_name(kind) + ": every such ray hits at its target");
    }
}

void test_skip_and_range()
{
    std::printf("test_skip_and_range\n");
    // Two unit quads, at y = 1 and y = 0, under a ray coming straight down from y = 2 away from their diagonals.
    mesh layers;
    for(const float y : {1.0f, 0.0f})
    {
        layers.add_triangle(math::vec3(0.0f, y, 0.0f), math::vec3(1.0f, y, 0.0f), math::vec3(1.0f, y, 1.0f));
        layers.add_triangle(math::vec3(0.0f, y, 0.0f), math::vec3(1.0f, y, 1.0f), math::vec3(0.0f, y, 1.0f));
    }
    const math::vec3 origin(0.75f, 2.0f, 0.25f);
    const math::vec3 down(0.0f, -1.0f, 0.0f);
    constexpr uint32_t no_skip = raytracing::triangle_scene::invalid_triangle;
    // Embree divides with a refined reciprocal, so its distances may be a float step off.
    constexpr float tolerance = 1e-6f;
    for(const raytracing::backend kind : get_backends())
    {
        const std::string name = get_name(kind);
        raytracing::triangle_scene scene;
        check(scene.build(layers.positions, layers.indices, kind), name + ": the layers build");
        const raytracing::ray_hit first = scene.intersect(origin, down, 0.0f);
        check(first.is_hit && first.triangle == 0 && std::fabs(first.t - 1.0f) <= tolerance,
              name + ": the upper layer is hit first");
        const raytracing::ray_hit skipped = scene.intersect(origin, down, 0.0f, first.triangle);
        check(skipped.is_hit && skipped.triangle == 2 && std::fabs(skipped.t - 2.0f) <= tolerance,
              name + ": skipping it reaches the lower layer");
        const raytracing::ray_hit short_ray = scene.intersect(origin, down, 0.0f, no_skip, 0.5f);
        check(!short_ray.is_hit && short_ray.t == 0.5f, name + ": a ray that ends before both misses");
        const raytracing::ray_hit late_start = scene.intersect(origin, down, 1.5f);
        check(late_start.is_hit && late_start.triangle == 2,
              name + ": a ray that starts past the upper layer hits the lower");
    }
}

void test_batches_answer_as_single_rays()
{
    std::printf("test_batches_answer_as_single_rays\n");
    const mesh geometry = merge(make_sphere(1.0f, 30, 40, math::vec3(0.0f)), make_soup(1500, 1.2f, 3u));
    const std::vector<raytracing::ray> rays = make_random_rays(geometry, 6000, 5u);
    for(const raytracing::backend kind : get_backends())
    {
        const std::string name = get_name(kind);
        raytracing::triangle_scene scene;
        check(scene.build(geometry.positions, geometry.indices, kind), name + ": the scene builds");
        std::vector<raytracing::ray_hit> batched(rays.size());
        // Batches of every size from one ray to past two packets, so full packets, partial ones and lone rays all run.
        size_t first = 0;
        size_t batch = 1;
        while(first < rays.size())
        {
            const size_t count = std::min(batch, rays.size() - first);
            scene.intersect(hpp::span<const raytracing::ray>(rays.data() + first, count),
                            hpp::span<raytracing::ray_hit>(batched.data() + first, count));
            first += count;
            batch = batch % (2 * raytracing::triangle_scene::packet_size + 3) + 1;
        }
        hit_comparison comparison;
        uint32_t different_triangle = 0;
        for(size_t i = 0; i < rays.size(); ++i)
        {
            const raytracing::ray& ray = rays[i];
            const raytracing::ray_hit single = scene.intersect(ray.origin,
                                                               ray.direction,
                                                               ray.t_near,
                                                               raytracing::triangle_scene::invalid_triangle,
                                                               ray.t_far);
            compare_hits(geometry, ray, single, batched[i], 1e-5f, comparison);
            const bool both_hit = single.is_hit && batched[i].is_hit;
            different_triangle += both_hit && single.triangle != batched[i].triangle ? 1u : 0u;
        }
        std::printf("  %s: %u rays, %u hits, hit/miss differs %u, distance differs %u, triangle differs %u\n",
                    name.c_str(),
                    comparison.rays,
                    comparison.hits,
                    comparison.hit_mismatches,
                    comparison.distance_mismatches,
                    different_triangle);
        check(comparison.hit_mismatches == 0 && comparison.distance_mismatches == 0,
              name + ": a batch finds the hits its rays find one by one");
    }
}

/// The triangles whose bounds come within @p reach of @p region, by brute force, sorted.
auto collect_by_bounds(const mesh& geometry, const math::bbox& region, float reach) -> std::vector<uint32_t>
{
    std::vector<uint32_t> result;
    for(uint32_t t = 0; t < uint32_t(geometry.indices.size() / 3); ++t)
    {
        const math::vec3& a = geometry.positions[geometry.indices[t * 3 + 0]];
        const math::vec3& b = geometry.positions[geometry.indices[t * 3 + 1]];
        const math::vec3& c = geometry.positions[geometry.indices[t * 3 + 2]];
        const math::vec3 minimum = math::min(a, math::min(b, c));
        const math::vec3 maximum = math::max(a, math::max(b, c));
        const math::vec3 gap = math::max(math::max(minimum - region.max, region.min - maximum), math::vec3(0.0f));
        if(math::dot(gap, gap) <= reach * reach)
        {
            result.push_back(t);
        }
    }
    return result;
}

/// The triangles with a corner within @p reach of @p region: a subset of the ones with any point that close.
auto collect_by_corners(const mesh& geometry, const math::bbox& region, float reach) -> std::vector<uint32_t>
{
    std::vector<uint32_t> result;
    for(uint32_t t = 0; t < uint32_t(geometry.indices.size() / 3); ++t)
    {
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            const math::vec3& p = geometry.positions[geometry.indices[t * 3 + corner]];
            const math::vec3 gap = math::max(math::max(region.min - p, p - region.max), math::vec3(0.0f));
            if(math::dot(gap, gap) <= reach * reach)
            {
                result.push_back(t);
                break;
            }
        }
    }
    return result;
}

void test_region_queries_agree()
{
    std::printf("test_region_queries_agree\n");
    const mesh geometry = merge(make_sphere(1.0f, 30, 40, math::vec3(0.0f)), make_soup(1500, 1.2f, 9u));
    const std::vector<raytracing::backend> backends = get_backends();
    std::vector<raytracing::triangle_scene> scenes(backends.size());
    for(size_t b = 0; b < backends.size(); ++b)
    {
        check(scenes[b].build(geometry.positions, geometry.indices, backends[b]),
              get_name(backends[b]) + ": the scene builds");
    }
    std::mt19937 random(13u);
    std::uniform_real_distribution<float> unit(-1.2f, 1.2f);
    std::uniform_real_distribution<float> size(0.0f, 0.3f);
    std::uniform_real_distribution<float> reach_of(0.0f, 0.3f);
    std::vector<uint32_t> buffer(8192);
    // Per backend: queries that listed a triangle the bounds test rules out, missed a triangle with a corner within
    // reach, listed one twice, or did not report an overflow; and queries that listed fewer than the bounds test, which
    // the contract allows.
    struct tally
    {
        uint32_t outside_bounds = 0;
        uint32_t missed_corner = 0;
        uint32_t duplicates = 0;
        uint32_t overflow_wrong = 0;
        uint32_t fewer_than_bounds = 0;
        uint64_t found = 0;
    };
    std::vector<tally> tallies(backends.size());
    const auto contains = [](const std::vector<uint32_t>& set, const std::vector<uint32_t>& subset) -> bool
    {
        return std::includes(set.begin(), set.end(), subset.begin(), subset.end());
    };
    constexpr uint32_t queries = 300;
    for(uint32_t q = 0; q < queries; ++q)
    {
        const math::vec3 corner(unit(random), unit(random), unit(random));
        const math::bbox region(corner, corner + math::vec3(size(random), size(random), size(random)));
        const float reach = reach_of(random);
        const std::vector<uint32_t> expected = collect_by_bounds(geometry, region, reach);
        const std::vector<uint32_t> corners = collect_by_corners(geometry, region, reach);
        for(size_t b = 0; b < scenes.size(); ++b)
        {
            tally& counts = tallies[b];
            const uint32_t count = scenes[b].collect_triangles(region, reach, buffer);
            std::vector<uint32_t> listed(buffer.begin(), buffer.begin() + std::min<size_t>(count, buffer.size()));
            std::sort(listed.begin(), listed.end());
            counts.found += listed.size();
            counts.duplicates += std::adjacent_find(listed.begin(), listed.end()) != listed.end() ? 1u : 0u;
            counts.outside_bounds += contains(expected, listed) ? 0u : 1u;
            counts.missed_corner += contains(listed, corners) ? 0u : 1u;
            counts.fewer_than_bounds += listed.size() < expected.size() ? 1u : 0u;
            // One short of its own full list, a backend must report the overflow rather than a partial list.
            if(!listed.empty())
            {
                const uint32_t capacity = uint32_t(listed.size() - 1);
                const uint32_t short_count =
                    scenes[b].collect_triangles(region, reach, hpp::span<uint32_t>(buffer.data(), capacity));
                counts.overflow_wrong += short_count == capacity + 1 ? 0u : 1u;
            }
        }
    }
    for(size_t b = 0; b < scenes.size(); ++b)
    {
        const tally& counts = tallies[b];
        const std::string name = get_name(backends[b]);
        std::printf("  %s: %u queries, %llu triangles found; listed one outside the bounds test %u, missed a corner "
                    "within reach %u, duplicates %u, wrong overflow %u; fewer than the bounds test %u\n",
                    name.c_str(),
                    queries,
                    (unsigned long long)counts.found,
                    counts.outside_bounds,
                    counts.missed_corner,
                    counts.duplicates,
                    counts.overflow_wrong,
                    counts.fewer_than_bounds);
        check(counts.found > 1000, name + ": the queries meaningfully find triangles");
        check(counts.outside_bounds == 0, name + ": lists no triangle whose bounds stay out of reach");
        check(counts.missed_corner == 0, name + ": lists every triangle with a corner within reach");
        check(counts.duplicates == 0, name + ": lists no triangle twice");
        check(counts.overflow_wrong == 0, name + ": a list that does not fit is reported as overflowing");
    }
}

using clock_type = std::chrono::steady_clock;

auto get_seconds_since(clock_type::time_point start) -> double
{
    return std::chrono::duration<double>(clock_type::now() - start).count();
}

void measure_throughput(const char* name, const mesh& geometry, const std::vector<raytracing::ray>& rays);

void test_backend_throughput()
{
    std::printf("test_backend_throughput\n");
    // A dense closed surface with clutter around it, and the rays a sign vote casts: 98 directions from each of many
    // points, over a short reach.
    constexpr uint32_t directions_per_point = 98;
    std::mt19937 random(17u);
    std::vector<math::vec3> directions(directions_per_point);
    for(math::vec3& direction : directions)
    {
        direction = make_random_direction(random);
    }
    // A bake's case: a mesh of a submesh's size, and votes from points near its surface over a short reach.
    {
        constexpr uint32_t floor_cells = 16;
        constexpr float floor_cell = 0.2f;
        const math::vec3 floor_origin(-1.6f, -1.1f, -1.6f);
        const mesh part =
            merge(make_sphere(1.0f, 24, 32, math::vec3(0.0f)), make_grid(floor_cells, floor_cell, floor_origin));
        std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
        std::uniform_real_distribution<float> across(0.0f, float(floor_cells) * floor_cell);
        std::uniform_real_distribution<float> offset(-0.08f, 0.08f);
        std::vector<raytracing::ray> rays;
        for(uint32_t p = 0; p < 3000; ++p)
        {
            // Near the sphere or near the floor, as band voxels are.
            const math::vec3 near_sphere = math::normalize(math::vec3(unit(random), unit(random), unit(random)));
            const math::vec3 near_floor = floor_origin + math::vec3(across(random), 0.0f, across(random));
            const math::vec3 origin =
                (p % 2 == 0 ? near_sphere : near_floor) + math::vec3(offset(random), offset(random), offset(random));
            for(const math::vec3& direction : directions)
            {
                rays.push_back({origin, direction, 0.0f, 0.3f});
            }
        }
        measure_throughput("a submesh, short rays from near its surface", part, rays);
    }
    // Dense, overlapping clutter, where the tree's quality decides.
    const mesh geometry = merge(make_sphere(1.0f, 200, 300, math::vec3(0.0f)), make_soup(20000, 1.5f, 21u));
    std::uniform_real_distribution<float> unit(-1.3f, 1.3f);
    std::vector<raytracing::ray> rays;
    for(uint32_t p = 0; p < 3000; ++p)
    {
        const math::vec3 origin(unit(random), unit(random), unit(random));
        for(const math::vec3& direction : directions)
        {
            rays.push_back({origin, direction, 0.0f, 0.2f});
        }
    }
    measure_throughput("dense overlapping clutter", geometry, rays);
}

/// Builds @p geometry on each backend and times @p rays one by one and in batches; the backends must hit alike.
void measure_throughput(const char* name, const mesh& geometry, const std::vector<raytracing::ray>& rays)
{
    std::printf("  %s:\n", name);
    const std::vector<raytracing::backend> backends = get_backends();
    std::vector<uint64_t> hit_counts(backends.size());
    for(size_t b = 0; b < backends.size(); ++b)
    {
        const raytracing::backend kind = backends[b];
        raytracing::triangle_scene scene;
        const clock_type::time_point build_start = clock_type::now();
        check(scene.build(geometry.positions, geometry.indices, kind), get_name(kind) + ": the scene builds");
        const double build_seconds = get_seconds_since(build_start);
        uint64_t single_hits = 0;
        const clock_type::time_point single_start = clock_type::now();
        for(const raytracing::ray& ray : rays)
        {
            const raytracing::ray_hit hit = scene.intersect(ray.origin,
                                                            ray.direction,
                                                            ray.t_near,
                                                            raytracing::triangle_scene::invalid_triangle,
                                                            ray.t_far);
            single_hits += hit.is_hit ? 1u : 0u;
        }
        const double single_seconds = get_seconds_since(single_start);
        std::vector<raytracing::ray_hit> hits(rays.size());
        const clock_type::time_point batch_start = clock_type::now();
        for(size_t first = 0; first < rays.size(); first += raytracing::triangle_scene::packet_size)
        {
            const size_t count = std::min<size_t>(raytracing::triangle_scene::packet_size, rays.size() - first);
            scene.intersect(hpp::span<const raytracing::ray>(rays.data() + first, count),
                            hpp::span<raytracing::ray_hit>(hits.data() + first, count));
        }
        const double batch_seconds = get_seconds_since(batch_start);
        hit_counts[b] = single_hits;
        std::printf("    %s: %zu triangles built in %.2f ms; %zu rays, %llu hit: %.1f ns per ray one by one, %.1f ns "
                    "per ray in batches of %u\n",
                    get_name(kind).c_str(),
                    geometry.indices.size() / 3,
                    build_seconds * 1e3,
                    rays.size(),
                    (unsigned long long)single_hits,
                    single_seconds * 1e9 / double(rays.size()),
                    batch_seconds * 1e9 / double(rays.size()),
                    raytracing::triangle_scene::packet_size);
    }
    check(hit_counts[0] > rays.size() / 20, std::string(name) + ": the rays meaningfully hit");
    check(std::adjacent_find(hit_counts.begin(), hit_counts.end(), std::not_equal_to<>()) == hit_counts.end(),
          std::string(name) + ": every backend hits with the same rays");
}

void run_raytracing_backends_suite(rtti::context& ctx)
{
    (void)ctx;
    RUN_CASE(test_lane_masks());
    RUN_CASE(test_closest_hits_match_brute_force());
    RUN_CASE(test_axis_parallel_rays_match_brute_force());
    RUN_CASE(test_huge_coordinates_build());
    RUN_CASE(test_broken_triangles_are_left_out());
    RUN_CASE(test_gpu_tree_matches_brute_force());
    RUN_CASE(test_tree_distance_matches_brute_force());
    RUN_CASE(test_gpu_box_tree_matches_brute_force());
    RUN_CASE(test_shared_edges_are_watertight());
    RUN_CASE(test_skip_and_range());
    RUN_CASE(test_batches_answer_as_single_rays());
    RUN_CASE(test_region_queries_agree());
    RUN_CASE(test_backend_throughput());
}

} // namespace

REGISTER_TEST_SUITE("raytracing backends", run_raytracing_backends_suite)
