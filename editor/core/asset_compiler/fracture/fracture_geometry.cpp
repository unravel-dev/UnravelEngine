#include "fracture_geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <tuple>

namespace unravel::fracture
{
// Named, not anonymous: a unity build joins sources and their anonymous namespaces.
namespace fracture_geometry_detail
{

auto cross_2d(const math::vec2& origin, const math::vec2& a, const math::vec2& b) -> double
{
    return (double(a.x) - origin.x) * (double(b.y) - origin.y) - (double(a.y) - origin.y) * (double(b.x) - origin.x);
}

/// Whether @p p lies inside or on the counter-clockwise triangle (a, b, c).
auto point_in_triangle(const math::vec2& p, const math::vec2& a, const math::vec2& b, const math::vec2& c) -> bool
{
    return cross_2d(a, b, p) >= 0.0 && cross_2d(b, c, p) >= 0.0 && cross_2d(c, a, p) >= 0.0;
}

/// Orders coplanar points counter-clockwise about @p normal.
void order_counter_clockwise(std::vector<math::vec3>& points, const math::vec3& normal)
{
    math::vec3 center(0.0f);
    for(const auto& point : points)
    {
        center += point;
    }
    center /= float(points.size());
    math::vec3 u;
    math::vec3 v;
    plane_basis(normal, u, v);
    std::sort(points.begin(),
              points.end(),
              [&](const math::vec3& lhs, const math::vec3& rhs)
              {
                  const auto dl = lhs - center;
                  const auto dr = rhs - center;
                  return std::atan2(math::dot(dl, v), math::dot(dl, u)) < std::atan2(math::dot(dr, v), math::dot(dr, u));
              });
}

/// Removes points closer than @p epsilon to the point before them, the last compared with the first too.
void remove_close_points(std::vector<math::vec3>& points, float epsilon)
{
    std::vector<math::vec3> kept;
    kept.reserve(points.size());
    for(const auto& point : points)
    {
        const bool is_close = std::any_of(kept.begin(),
                                          kept.end(),
                                          [&](const math::vec3& other)
                                          {
                                              return math::distance(other, point) <= epsilon;
                                          });
        if(!is_close)
        {
            kept.push_back(point);
        }
    }
    points.swap(kept);
}

/// Splices @p hole into @p polygon through a bridge from the hole's rightmost point to a point of the polygon it
/// can see. Returns false when no such point is found.
auto bridge_hole(std::vector<polygon_point>& polygon, const std::vector<polygon_point>& hole) -> bool
{
    if(hole.size() < 3 || polygon.size() < 3)
    {
        return false;
    }
    std::size_t rightmost = 0;
    for(std::size_t i = 1; i < hole.size(); ++i)
    {
        const auto& candidate = hole[i].position;
        const auto& best = hole[rightmost].position;
        if(candidate.x > best.x || (candidate.x == best.x && candidate.y < best.y))
        {
            rightmost = i;
        }
    }
    const math::vec2 m = hole[rightmost].position;

    // The nearest polygon edge the ray from m towards +x crosses.
    double nearest_x = std::numeric_limits<double>::max();
    std::size_t nearest_edge = polygon.size();
    for(std::size_t i = 0; i < polygon.size(); ++i)
    {
        const auto& a = polygon[i].position;
        const auto& b = polygon[(i + 1) % polygon.size()].position;
        if(a.y == b.y)
        {
            continue;
        }
        const bool spans = (a.y <= m.y && b.y >= m.y) || (b.y <= m.y && a.y >= m.y);
        if(!spans)
        {
            continue;
        }
        const double x = double(a.x) + (double(m.y) - a.y) * (double(b.x) - a.x) / (double(b.y) - a.y);
        if(x >= m.x && x < nearest_x)
        {
            nearest_x = x;
            nearest_edge = i;
        }
    }
    if(nearest_edge == polygon.size())
    {
        return false;
    }

    const std::size_t edge_next = (nearest_edge + 1) % polygon.size();
    std::size_t visible = polygon[nearest_edge].position.x > polygon[edge_next].position.x ? nearest_edge : edge_next;
    const math::vec2 hit(float(nearest_x), m.y);
    const math::vec2 p = polygon[visible].position;

    // A reflex corner inside the triangle (m, hit, p) would block the view: take the one with the smallest angle.
    const bool triangle_ccw = cross_2d(m, hit, p) > 0.0;
    double best_angle = std::numeric_limits<double>::max();
    double best_distance = std::numeric_limits<double>::max();
    for(std::size_t i = 0; i < polygon.size(); ++i)
    {
        if(i == visible)
        {
            continue;
        }
        const auto& prev = polygon[(i + polygon.size() - 1) % polygon.size()].position;
        const auto& cur = polygon[i].position;
        const auto& next = polygon[(i + 1) % polygon.size()].position;
        const bool reflex = cross_2d(prev, cur, next) <= 0.0;
        if(!reflex || cur.x < m.x)
        {
            continue;
        }
        const bool inside = triangle_ccw ? point_in_triangle(cur, m, hit, p) : point_in_triangle(cur, m, p, hit);
        if(!inside)
        {
            continue;
        }
        const double angle = std::abs(std::atan2(double(cur.y) - m.y, double(cur.x) - m.x));
        const double distance = math::distance(cur, m);
        if(angle < best_angle || (angle == best_angle && distance < best_distance))
        {
            best_angle = angle;
            best_distance = distance;
            visible = i;
        }
    }

    std::vector<polygon_point> spliced;
    spliced.reserve(polygon.size() + hole.size() + 2);
    spliced.insert(spliced.end(), polygon.begin(), polygon.begin() + std::ptrdiff_t(visible) + 1);
    for(std::size_t k = 0; k <= hole.size(); ++k)
    {
        spliced.push_back(hole[(rightmost + k) % hole.size()]);
    }
    spliced.push_back(polygon[visible]);
    spliced.insert(spliced.end(), polygon.begin() + std::ptrdiff_t(visible) + 1, polygon.end());
    polygon.swap(spliced);
    return true;
}

/// Whether the corner at @p cur of the remaining polygon is an ear: convex, with no other corner inside it.
auto is_ear(const std::vector<polygon_point>& points,
            const std::vector<std::uint32_t>& remaining,
            std::size_t prev,
            std::size_t cur,
            std::size_t next,
            bool require_empty) -> bool
{
    const auto& a = points[remaining[prev]].position;
    const auto& b = points[remaining[cur]].position;
    const auto& c = points[remaining[next]].position;
    if(cross_2d(a, b, c) <= 0.0)
    {
        return false;
    }
    if(!require_empty)
    {
        return true;
    }
    for(std::size_t k = 0; k < remaining.size(); ++k)
    {
        if(k == prev || k == cur || k == next)
        {
            continue;
        }
        const auto& q = points[remaining[k]].position;
        if(q == a || q == b || q == c)
        {
            continue;
        }
        if(point_in_triangle(q, a, b, c))
        {
            return false;
        }
    }
    return true;
}

} // namespace fracture_geometry_detail

random_stream::random_stream(std::uint64_t seed) : state_(seed ^ 0x6A09E667F3BCC909ull)
{
    next();
}

auto random_stream::next() -> std::uint64_t
{
    std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

auto random_stream::uniform() -> float
{
    return float(next() >> 40) * (1.0f / 16777216.0f);
}

auto random_stream::range(float low, float high) -> float
{
    return low + (high - low) * uniform();
}

auto random_stream::normal() -> float
{
    const float u1 = 1.0f - uniform();
    const float u2 = uniform();
    return std::sqrt(-2.0f * std::log(u1)) * std::cos(6.28318530718f * u2);
}

void triangle_tree::build(const std::vector<math::vec3>& positions,
                          const std::vector<std::array<std::uint32_t, 3>>& triangles)
{
    positions_ = &positions;
    triangles_ = &triangles;
    nodes_.clear();
    triangle_bounds_.resize(triangles.size());
    for(std::size_t i = 0; i < triangles.size(); ++i)
    {
        math::bbox bounds;
        for(const auto index : triangles[i])
        {
            bounds.add_point(positions[index]);
        }
        triangle_bounds_[i] = bounds;
    }
    order_.resize(triangles.size());
    std::iota(order_.begin(), order_.end(), std::uint32_t(0));
    if(!triangles.empty())
    {
        nodes_.reserve(triangles.size() * 2 / 3 + 1);
        build_node(0, std::uint32_t(triangles.size()));
    }
}

auto triangle_tree::build_node(std::uint32_t begin, std::uint32_t end) -> std::uint32_t
{
    const auto index = std::uint32_t(nodes_.size());
    nodes_.emplace_back();
    math::bbox bounds;
    math::bbox centers;
    for(std::uint32_t i = begin; i < end; ++i)
    {
        const auto& triangle_bounds = triangle_bounds_[order_[i]];
        bounds.add_point(triangle_bounds.min);
        bounds.add_point(triangle_bounds.max);
        centers.add_point(triangle_bounds.get_center());
    }
    nodes_[index].bounds = bounds;
    if(end - begin <= 4)
    {
        nodes_[index].first = begin;
        nodes_[index].count = end - begin;
        return index;
    }
    const auto extent = centers.get_dimensions();
    const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
    const std::uint32_t middle = (begin + end) / 2;
    std::nth_element(order_.begin() + begin,
                     order_.begin() + middle,
                     order_.begin() + end,
                     [&](std::uint32_t lhs, std::uint32_t rhs)
                     {
                         return triangle_bounds_[lhs].get_center()[axis] < triangle_bounds_[rhs].get_center()[axis];
                     });
    const auto first = build_node(begin, middle);
    const auto second = build_node(middle, end);
    nodes_[index].first = first;
    nodes_[index].second = second;
    nodes_[index].count = 0;
    return index;
}

void triangle_tree::query(const math::bbox& bounds, std::vector<std::uint32_t>& out) const
{
    if(nodes_.empty())
    {
        return;
    }
    std::vector<std::uint32_t> stack{0};
    while(!stack.empty())
    {
        const auto& node = nodes_[stack.back()];
        stack.pop_back();
        if(!node.bounds.intersect(bounds))
        {
            continue;
        }
        if(node.count > 0)
        {
            for(std::uint32_t i = node.first; i < node.first + node.count; ++i)
            {
                if(triangle_bounds_[order_[i]].intersect(bounds))
                {
                    out.push_back(order_[i]);
                }
            }
            continue;
        }
        stack.push_back(node.first);
        stack.push_back(node.second);
    }
}

auto triangle_tree::count_crossings(const math::vec3& origin, const math::vec3& direction) const -> std::uint32_t
{
    std::uint32_t crossings = 0;
    const math::vec3 inverse(1.0f / direction.x, 1.0f / direction.y, 1.0f / direction.z);
    std::vector<std::uint32_t> stack{0};
    while(!stack.empty())
    {
        const auto& node = nodes_[stack.back()];
        stack.pop_back();
        const auto t0 = (node.bounds.min - origin) * inverse;
        const auto t1 = (node.bounds.max - origin) * inverse;
        const auto near_t = math::min(t0, t1);
        const auto far_t = math::max(t0, t1);
        const float enter = std::max(std::max(near_t.x, near_t.y), near_t.z);
        const float leave = std::min(std::min(far_t.x, far_t.y), far_t.z);
        if(leave < 0.0f || enter > leave)
        {
            continue;
        }
        if(node.count == 0)
        {
            stack.push_back(node.first);
            stack.push_back(node.second);
            continue;
        }
        for(std::uint32_t i = node.first; i < node.first + node.count; ++i)
        {
            const auto& triangle = (*triangles_)[order_[i]];
            const auto& a = (*positions_)[triangle[0]];
            const auto& b = (*positions_)[triangle[1]];
            const auto& c = (*positions_)[triangle[2]];
            const auto edge1 = b - a;
            const auto edge2 = c - a;
            const auto p = math::cross(direction, edge2);
            const float determinant = math::dot(edge1, p);
            if(std::abs(determinant) < 1e-12f)
            {
                continue;
            }
            const float inverse_determinant = 1.0f / determinant;
            const auto s = origin - a;
            const float u = math::dot(s, p) * inverse_determinant;
            if(u < 0.0f || u > 1.0f)
            {
                continue;
            }
            const auto q = math::cross(s, edge1);
            const float v = math::dot(direction, q) * inverse_determinant;
            if(v < 0.0f || u + v > 1.0f)
            {
                continue;
            }
            const float t = math::dot(edge2, q) * inverse_determinant;
            if(t > 0.0f)
            {
                ++crossings;
            }
        }
    }
    return crossings;
}

auto triangle_tree::contains(const math::vec3& point) const -> bool
{
    if(nodes_.empty())
    {
        return false;
    }
    static const std::array<math::vec3, 3> directions{math::normalize(math::vec3(1.0f, 0.31f, 0.17f)),
                                                      math::normalize(math::vec3(-0.23f, 1.0f, 0.41f)),
                                                      math::normalize(math::vec3(0.37f, -0.29f, 1.0f))};
    int votes = 0;
    for(const auto& direction : directions)
    {
        if(count_crossings(point, direction) % 2 == 1)
        {
            ++votes;
        }
    }
    return votes >= 2;
}

auto convex_polyhedron::from_box(const math::bbox& bounds) -> convex_polyhedron
{
    using namespace fracture_geometry_detail;
    const auto& lo = bounds.min;
    const auto& hi = bounds.max;
    const std::array<math::vec3, 8> corners{math::vec3(lo.x, lo.y, lo.z),
                                            math::vec3(hi.x, lo.y, lo.z),
                                            math::vec3(lo.x, hi.y, lo.z),
                                            math::vec3(hi.x, hi.y, lo.z),
                                            math::vec3(lo.x, lo.y, hi.z),
                                            math::vec3(hi.x, lo.y, hi.z),
                                            math::vec3(lo.x, hi.y, hi.z),
                                            math::vec3(hi.x, hi.y, hi.z)};
    convex_polyhedron result;
    for(int axis = 0; axis < 3; ++axis)
    {
        for(int side = 0; side < 2; ++side)
        {
            std::vector<math::vec3> face;
            for(int corner = 0; corner < 8; ++corner)
            {
                if(((corner >> axis) & 1) == side)
                {
                    face.push_back(corners[std::size_t(corner)]);
                }
            }
            math::vec3 normal(0.0f);
            normal[axis] = side == 0 ? -1.0f : 1.0f;
            order_counter_clockwise(face, normal);
            polyhedron_face made;
            made.corners = std::move(face);
            made.plane.normal = normal;
            made.plane.offset = side == 0 ? -lo[axis] : hi[axis];
            result.faces_.push_back(std::move(made));
        }
    }
    return result;
}

auto convex_polyhedron::clip(const cell_plane& plane, float epsilon) -> bool
{
    using namespace fracture_geometry_detail;
    const auto& normal = plane.normal;
    const float offset = plane.offset;
    float lowest = std::numeric_limits<float>::max();
    float highest = -std::numeric_limits<float>::max();
    for(const auto& face : faces_)
    {
        for(const auto& corner : face.corners)
        {
            const float distance = math::dot(normal, corner) - offset;
            lowest = std::min(lowest, distance);
            highest = std::max(highest, distance);
        }
    }
    if(highest <= epsilon)
    {
        return false;
    }
    if(lowest >= -epsilon)
    {
        faces_.clear();
        return true;
    }

    std::vector<polyhedron_face> kept;
    std::vector<math::vec3> cut_points;
    for(const auto& face : faces_)
    {
        std::vector<math::vec3> out;
        const auto& corners = face.corners;
        for(std::size_t i = 0; i < corners.size(); ++i)
        {
            const auto& a = corners[i];
            const auto& b = corners[(i + 1) % corners.size()];
            const float da = math::dot(normal, a) - offset;
            const float db = math::dot(normal, b) - offset;
            if(da <= epsilon)
            {
                out.push_back(a);
                if(da >= -epsilon)
                {
                    cut_points.push_back(a);
                }
            }
            const bool crosses = (da < -epsilon && db > epsilon) || (da > epsilon && db < -epsilon);
            if(crosses)
            {
                // From the lower endpoint, so the two faces that share this edge get the same point.
                const bool a_first = std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
                const auto& p = a_first ? a : b;
                const auto& q = a_first ? b : a;
                const float dp = a_first ? da : db;
                const float dq = a_first ? db : da;
                const auto point = p + (q - p) * (dp / (dp - dq));
                out.push_back(point);
                cut_points.push_back(point);
            }
        }
        remove_close_points(out, epsilon);
        if(out.size() >= 3)
        {
            polyhedron_face made;
            made.corners = std::move(out);
            made.plane = face.plane;
            kept.push_back(std::move(made));
        }
    }
    remove_close_points(cut_points, epsilon);
    if(cut_points.size() >= 3)
    {
        order_counter_clockwise(cut_points, normal);
        polyhedron_face made;
        made.corners = std::move(cut_points);
        made.plane = plane;
        kept.push_back(std::move(made));
    }
    faces_.swap(kept);
    return true;
}

auto convex_polyhedron::faces() const -> const std::vector<polyhedron_face>&
{
    return faces_;
}

auto convex_polyhedron::contains(const math::vec3& point, float epsilon) const -> bool
{
    return std::all_of(faces_.begin(),
                       faces_.end(),
                       [&](const polyhedron_face& face)
                       {
                           return math::dot(face.plane.normal, point) <= face.plane.offset + epsilon;
                       });
}

auto convex_polyhedron::empty() const -> bool
{
    return faces_.size() < 4;
}

auto convex_polyhedron::bounds() const -> math::bbox
{
    math::bbox result;
    for(const auto& face : faces_)
    {
        for(const auto& corner : face.corners)
        {
            result.add_point(corner);
        }
    }
    return result;
}

auto convex_polyhedron::max_distance(const math::vec3& point) const -> float
{
    float result = 0.0f;
    for(const auto& face : faces_)
    {
        for(const auto& corner : face.corners)
        {
            result = std::max(result, math::distance(corner, point));
        }
    }
    return result;
}

auto convex_polyhedron::volume() const -> float
{
    if(empty())
    {
        return 0.0f;
    }
    const auto reference = bounds().get_center();
    double total = 0.0;
    for(const auto& item : faces_)
    {
        const auto& face = item.corners;
        for(std::size_t i = 1; i + 1 < face.size(); ++i)
        {
            const auto a = face[0] - reference;
            const auto b = face[i] - reference;
            const auto c = face[i + 1] - reference;
            total += double(math::dot(a, math::cross(b, c)));
        }
    }
    return float(total / 6.0);
}

auto signed_area_2x(const std::vector<polygon_point>& loop) -> float
{
    double total = 0.0;
    for(std::size_t i = 0; i < loop.size(); ++i)
    {
        const auto& a = loop[i].position;
        const auto& b = loop[(i + 1) % loop.size()].position;
        total += double(a.x) * b.y - double(b.x) * a.y;
    }
    return float(total);
}

auto loop_contains(const std::vector<polygon_point>& loop, const math::vec2& point) -> bool
{
    bool inside = false;
    for(std::size_t i = 0, j = loop.size() - 1; i < loop.size(); j = i++)
    {
        const auto& a = loop[i].position;
        const auto& b = loop[j].position;
        if((a.y > point.y) != (b.y > point.y))
        {
            const double x = double(b.x) + (double(point.y) - b.y) * (double(a.x) - b.x) / (double(a.y) - b.y);
            if(point.x < x)
            {
                inside = !inside;
            }
        }
    }
    return inside;
}

auto triangulate_polygon(const std::vector<polygon_point>& outer,
                         const std::vector<std::vector<polygon_point>>& holes,
                         std::vector<std::uint32_t>& out) -> bool
{
    using namespace fracture_geometry_detail;
    std::vector<polygon_point> polygon = outer;
    bool complete = true;

    std::vector<const std::vector<polygon_point>*> ordered_holes;
    for(const auto& hole : holes)
    {
        if(hole.size() >= 3)
        {
            ordered_holes.push_back(&hole);
        }
    }
    auto rightmost_x = [](const std::vector<polygon_point>& loop)
    {
        float result = -std::numeric_limits<float>::max();
        for(const auto& point : loop)
        {
            result = std::max(result, point.position.x);
        }
        return result;
    };
    std::sort(ordered_holes.begin(),
              ordered_holes.end(),
              [&](const std::vector<polygon_point>* lhs, const std::vector<polygon_point>* rhs)
              {
                  return rightmost_x(*lhs) > rightmost_x(*rhs);
              });
    for(const auto* hole : ordered_holes)
    {
        if(!bridge_hole(polygon, *hole))
        {
            complete = false;
        }
    }

    std::vector<std::uint32_t> remaining(polygon.size());
    std::iota(remaining.begin(), remaining.end(), std::uint32_t(0));
    while(remaining.size() > 3)
    {
        bool clipped = false;
        for(int pass = 0; pass < 2 && !clipped; ++pass)
        {
            const bool require_empty = pass == 0;
            for(std::size_t cur = 0; cur < remaining.size(); ++cur)
            {
                const std::size_t prev = (cur + remaining.size() - 1) % remaining.size();
                const std::size_t next = (cur + 1) % remaining.size();
                if(!is_ear(polygon, remaining, prev, cur, next, require_empty))
                {
                    continue;
                }
                out.push_back(polygon[remaining[prev]].id);
                out.push_back(polygon[remaining[cur]].id);
                out.push_back(polygon[remaining[next]].id);
                remaining.erase(remaining.begin() + std::ptrdiff_t(cur));
                clipped = true;
                break;
            }
        }
        if(clipped)
        {
            continue;
        }
        // No convex corner left: drop a corner that turns no area (collinear), or give up.
        bool dropped = false;
        for(std::size_t cur = 0; cur < remaining.size(); ++cur)
        {
            const std::size_t prev = (cur + remaining.size() - 1) % remaining.size();
            const std::size_t next = (cur + 1) % remaining.size();
            const auto turn = cross_2d(polygon[remaining[prev]].position,
                                       polygon[remaining[cur]].position,
                                       polygon[remaining[next]].position);
            if(std::abs(turn) <= 1e-12)
            {
                remaining.erase(remaining.begin() + std::ptrdiff_t(cur));
                dropped = true;
                break;
            }
        }
        if(!dropped)
        {
            return false;
        }
    }
    if(remaining.size() == 3)
    {
        const auto turn = cross_2d(polygon[remaining[0]].position,
                                   polygon[remaining[1]].position,
                                   polygon[remaining[2]].position);
        if(turn > 0.0)
        {
            out.push_back(polygon[remaining[0]].id);
            out.push_back(polygon[remaining[1]].id);
            out.push_back(polygon[remaining[2]].id);
        }
    }
    return complete;
}

auto triangle_overlap(const std::array<math::vec2, 3>& a, const std::array<math::vec2, 3>& b) -> overlap_2d
{
    using namespace fracture_geometry_detail;
    auto counter_clockwise = [](std::array<math::vec2, 3> triangle)
    {
        if(cross_2d(triangle[0], triangle[1], triangle[2]) < 0.0)
        {
            std::swap(triangle[1], triangle[2]);
        }
        return triangle;
    };
    const auto clip_triangle = counter_clockwise(b);
    std::vector<math::vec2> polygon;
    const auto subject = counter_clockwise(a);
    polygon.assign(subject.begin(), subject.end());
    for(std::size_t edge = 0; edge < 3 && !polygon.empty(); ++edge)
    {
        const auto& e0 = clip_triangle[edge];
        const auto& e1 = clip_triangle[(edge + 1) % 3];
        std::vector<math::vec2> out;
        for(std::size_t i = 0; i < polygon.size(); ++i)
        {
            const auto& p = polygon[i];
            const auto& q = polygon[(i + 1) % polygon.size()];
            const double dp = cross_2d(e0, e1, p);
            const double dq = cross_2d(e0, e1, q);
            if(dp >= 0.0)
            {
                out.push_back(p);
            }
            if((dp >= 0.0) != (dq >= 0.0))
            {
                const double t = dp / (dp - dq);
                out.push_back(p + (q - p) * float(t));
            }
        }
        polygon.swap(out);
    }
    overlap_2d result;
    if(polygon.size() < 3)
    {
        return result;
    }
    double area = 0.0;
    double cx = 0.0;
    double cy = 0.0;
    for(std::size_t i = 1; i + 1 < polygon.size(); ++i)
    {
        const double piece = cross_2d(polygon[0], polygon[i], polygon[i + 1]) * 0.5;
        area += piece;
        cx += piece * (double(polygon[0].x) + polygon[i].x + polygon[i + 1].x) / 3.0;
        cy += piece * (double(polygon[0].y) + polygon[i].y + polygon[i + 1].y) / 3.0;
    }
    if(area <= 0.0)
    {
        return result;
    }
    result.area = float(area);
    result.centroid = math::vec2(float(cx / area), float(cy / area));
    return result;
}

void plane_basis(const math::vec3& normal, math::vec3& u, math::vec3& v)
{
    const math::vec3 helper = std::abs(normal.x) < 0.9f ? math::vec3(1.0f, 0.0f, 0.0f) : math::vec3(0.0f, 1.0f, 0.0f);
    u = math::normalize(math::cross(helper, normal));
    v = math::cross(normal, u);
}

auto largest_axis(const math::vec3& size) -> int
{
    return size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
}

} // namespace unravel::fracture
