#include "fracture_surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <unordered_map>

namespace unravel::fracture
{
// Named, not anonymous: a unity build joins sources and their anonymous namespaces.
namespace fracture_surface_detail
{

auto pair_key(std::uint32_t a, std::uint32_t b) -> std::uint64_t
{
    return (std::uint64_t(a) << 32) | std::uint64_t(b);
}

/// The polygon's normal by Newell's method, not normalized.
auto polygon_normal(const cut_surface& surface, const cut_surface::polygon& polygon) -> math::vec3
{
    math::vec3 normal(0.0f);
    const auto count = polygon.corners.size();
    for(std::size_t i = 0; i < count; ++i)
    {
        const auto& a = surface.positions[surface.vertex_positions[polygon.corners[i]]];
        const auto& b = surface.positions[surface.vertex_positions[polygon.corners[(i + 1) % count]]];
        normal.x += (a.y - b.y) * (a.z + b.z);
        normal.y += (a.z - b.z) * (a.x + b.x);
        normal.z += (a.x - b.x) * (a.y + b.y);
    }
    return normal;
}

auto mix_vertex(const vertex& a, const vertex& b, float t) -> vertex
{
    vertex result;
    result.position = math::mix(a.position, b.position, t);
    const auto normal = math::mix(a.normal, b.normal, t);
    const float normal_length = math::length(normal);
    result.normal = normal_length > 1e-12f ? normal / normal_length : a.normal;
    const auto tangent = math::mix(math::vec3(a.tangent), math::vec3(b.tangent), t);
    const float tangent_length = math::length(tangent);
    result.tangent = math::vec4(tangent_length > 1e-12f ? tangent / tangent_length : math::vec3(a.tangent), a.tangent.w);
    result.uv0 = math::mix(a.uv0, b.uv0, t);
    result.uv1 = math::mix(a.uv1, b.uv1, t);
    result.color = math::mix(a.color, b.color, t);
    return result;
}

/// Cuts edges of the surface across one plane, so polygons that share an edge share the corner the cut makes on it.
class edge_cutter
{
public:
    edge_cutter(cut_surface& surface, std::vector<float>& distances) : surface_(surface), distances_(distances)
    {
    }

    /// The vertex where the edge between vertices @p a and @p b meets the plane.
    auto cut(std::uint32_t a, std::uint32_t b) -> std::uint32_t
    {
        const std::uint32_t low = std::min(a, b);
        const std::uint32_t high = std::max(a, b);
        const auto key = pair_key(low, high);
        if(const auto found = vertex_cuts_.find(key); found != vertex_cuts_.end())
        {
            return found->second;
        }
        const auto low_position = surface_.vertex_positions[low];
        const auto high_position = surface_.vertex_positions[high];
        const float t = distances_[low_position] / (distances_[low_position] - distances_[high_position]);
        auto made = mix_vertex(surface_.vertices[low], surface_.vertices[high], t);
        const auto position = cut_position(low_position, high_position);
        made.position = surface_.positions[position];
        const auto index = std::uint32_t(surface_.vertices.size());
        surface_.vertices.push_back(made);
        surface_.vertex_positions.push_back(position);
        vertex_cuts_.emplace(key, index);
        return index;
    }

private:
    /// The position where the edge between positions @p a and @p b meets the plane, computed from the lower id, so
    /// every vertex on that edge gets the same point.
    auto cut_position(std::uint32_t a, std::uint32_t b) -> std::uint32_t
    {
        const std::uint32_t low = std::min(a, b);
        const std::uint32_t high = std::max(a, b);
        const auto key = pair_key(low, high);
        if(const auto found = position_cuts_.find(key); found != position_cuts_.end())
        {
            return found->second;
        }
        const float t = distances_[low] / (distances_[low] - distances_[high]);
        const auto point = surface_.positions[low] + (surface_.positions[high] - surface_.positions[low]) * t;
        const auto index = std::uint32_t(surface_.positions.size());
        surface_.positions.push_back(point);
        distances_.push_back(0.0f);
        position_cuts_.emplace(key, index);
        return index;
    }

    cut_surface& surface_;
    std::vector<float>& distances_;
    std::unordered_map<std::uint64_t, std::uint32_t> vertex_cuts_;
    std::unordered_map<std::uint64_t, std::uint32_t> position_cuts_;
};

/// The edges of the surface's holes: each edge with no polygon on its other side, turned so the face that closes
/// the hole runs along it the way the surface's own faces do.
auto collect_open_edges(const cut_surface& surface) -> std::vector<std::pair<std::uint32_t, std::uint32_t>>
{
    std::map<std::uint64_t, int> edge_counts;
    for(const auto& polygon : surface.polygons)
    {
        const auto count = polygon.corners.size();
        for(std::size_t i = 0; i < count; ++i)
        {
            const auto a = surface.vertex_positions[polygon.corners[i]];
            const auto b = surface.vertex_positions[polygon.corners[(i + 1) % count]];
            if(a != b)
            {
                ++edge_counts[pair_key(a, b)];
            }
        }
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    for(const auto& [key, count] : edge_counts)
    {
        const auto a = std::uint32_t(key >> 32);
        const auto b = std::uint32_t(key & 0xFFFFFFFFu);
        const auto reverse = edge_counts.find(pair_key(b, a));
        const int reverse_count = reverse == edge_counts.end() ? 0 : reverse->second;
        for(int k = reverse_count; k < count; ++k)
        {
            edges.emplace_back(b, a);
        }
    }
    return edges;
}

auto plane_distance(const cell_plane& plane, const math::vec3& point) -> float
{
    return math::dot(plane.normal, point) - plane.offset;
}

/// A chain of open edges on one cell face: closed when it comes back to its start, open when it starts and ends on
/// the face's border.
struct outline
{
    std::vector<std::uint32_t> points;
    bool closed{false};
};

/// Chains @p segments into outlines: open chains from the points nothing leads into, then the closed loops left.
/// Counts in @p broken the chains that neither close nor start at a free point.
auto chain_outlines(const std::vector<std::pair<std::uint32_t, std::uint32_t>>& segments, std::uint32_t& broken)
    -> std::vector<outline>
{
    std::map<std::uint32_t, std::vector<std::size_t>> outgoing;
    std::map<std::uint32_t, int> incoming;
    for(std::size_t i = 0; i < segments.size(); ++i)
    {
        outgoing[segments[i].first].push_back(i);
        ++incoming[segments[i].second];
    }
    std::vector<std::uint8_t> used(segments.size(), 0);
    auto next_unused = [&](std::uint32_t point) -> std::size_t
    {
        const auto found = outgoing.find(point);
        if(found == outgoing.end())
        {
            return segments.size();
        }
        for(const auto candidate : found->second)
        {
            if(used[candidate] == 0)
            {
                return candidate;
            }
        }
        return segments.size();
    };

    std::vector<outline> outlines;
    // Open chains first: they start where no edge comes in.
    for(std::size_t start = 0; start < segments.size(); ++start)
    {
        if(used[start] != 0 || incoming.count(segments[start].first) != 0)
        {
            continue;
        }
        outline made;
        made.points.push_back(segments[start].first);
        for(std::size_t current = start; current != segments.size(); current = next_unused(made.points.back()))
        {
            used[current] = 1;
            made.points.push_back(segments[current].second);
        }
        outlines.push_back(std::move(made));
    }
    for(std::size_t start = 0; start < segments.size(); ++start)
    {
        if(used[start] != 0)
        {
            continue;
        }
        outline made;
        made.points.push_back(segments[start].first);
        std::size_t current = start;
        while(current != segments.size())
        {
            used[current] = 1;
            const auto point = segments[current].second;
            if(point == made.points.front())
            {
                made.closed = true;
                break;
            }
            made.points.push_back(point);
            current = next_unused(point);
        }
        if(made.closed && made.points.size() >= 3)
        {
            outlines.push_back(std::move(made));
        }
        else
        {
            ++broken;
        }
    }
    return outlines;
}

/// The place of @p point along the border of a convex polygon @p corners: the index of the edge it lies on plus how
/// far along that edge, so walking the border counter-clockwise visits places in increasing order.
auto border_place(const std::vector<math::vec2>& corners, const math::vec2& point) -> float
{
    float best_distance = std::numeric_limits<float>::max();
    float best_place = 0.0f;
    for(std::size_t i = 0; i < corners.size(); ++i)
    {
        const auto& a = corners[i];
        const auto& b = corners[(i + 1) % corners.size()];
        const auto edge = b - a;
        const float length_squared = math::dot(edge, edge);
        const float t = length_squared > 0.0f ? std::clamp(math::dot(point - a, edge) / length_squared, 0.0f, 1.0f)
                                              : 0.0f;
        const float distance = math::distance(a + edge * t, point);
        if(distance < best_distance)
        {
            best_distance = distance;
            best_place = float(i) + t;
        }
    }
    return best_place;
}

/// How far forward along a border of @p count edges place @p to lies from place @p from, in [0, count).
auto forward_distance(float from, float to, float count) -> float
{
    float distance = std::fmod(to - from, count);
    if(distance < 0.0f)
    {
        distance += count;
    }
    return distance;
}

/// Makes the position ids of a cell's corners, so the faces that share a corner share its id.
class corner_positions
{
public:
    corner_positions(cut_surface& surface, float epsilon) : surface_(surface), epsilon_(epsilon)
    {
    }

    auto get(const math::vec3& point) -> std::uint32_t
    {
        for(const auto id : ids_)
        {
            if(math::distance(surface_.positions[id], point) <= epsilon_)
            {
                return id;
            }
        }
        const auto id = std::uint32_t(surface_.positions.size());
        surface_.positions.push_back(point);
        ids_.push_back(id);
        return id;
    }

private:
    cut_surface& surface_;
    float epsilon_{0.0f};
    std::vector<std::uint32_t> ids_;
};

/// The loops that close one cell face: each loop of position ids, counter-clockwise about the face's normal for a
/// solid part and clockwise for a hole in one.
struct face_loops
{
    std::vector<std::vector<std::uint32_t>> outers;
    std::vector<std::vector<std::uint32_t>> holes;
};

/// Joins the open outlines on a face through the face's border into closed loops. Counts the ones it cannot close.
auto close_along_border(const std::vector<outline>& open_outlines,
                        const std::vector<math::vec2>& border,
                        const std::vector<std::uint32_t>& border_ids,
                        const cut_surface& surface,
                        const math::vec3& u,
                        const math::vec3& v,
                        std::uint32_t& broken) -> std::vector<std::vector<std::uint32_t>>
{
    const float count = float(border.size());
    auto to_2d = [&](std::uint32_t id)
    {
        const auto& position = surface.positions[id];
        return math::vec2(math::dot(position, u), math::dot(position, v));
    };
    std::vector<float> entries;
    std::vector<float> exits;
    for(const auto& item : open_outlines)
    {
        entries.push_back(border_place(border, to_2d(item.points.front())));
        exits.push_back(border_place(border, to_2d(item.points.back())));
    }

    constexpr float same_place = 1e-5f;
    std::vector<std::uint8_t> visited(open_outlines.size(), 0);
    std::vector<std::vector<std::uint32_t>> loops;
    for(std::size_t first = 0; first < open_outlines.size(); ++first)
    {
        if(visited[first] != 0)
        {
            continue;
        }
        std::vector<std::uint32_t> loop;
        std::size_t current = first;
        bool closed = false;
        for(std::size_t step = 0; step <= open_outlines.size(); ++step)
        {
            visited[current] = 1;
            for(const auto id : open_outlines[current].points)
            {
                if(loop.empty() || loop.back() != id)
                {
                    loop.push_back(id);
                }
            }
            // The next outline to start along the border, counter-clockwise from where this one ends.
            const float exit = exits[current];
            std::size_t next = open_outlines.size();
            float next_distance = std::numeric_limits<float>::max();
            for(std::size_t candidate = 0; candidate < open_outlines.size(); ++candidate)
            {
                if(visited[candidate] != 0 && candidate != first)
                {
                    continue;
                }
                const float distance = forward_distance(exit, entries[candidate], count);
                if(distance < next_distance)
                {
                    next_distance = distance;
                    next = candidate;
                }
            }
            if(next == open_outlines.size())
            {
                break;
            }
            // The border's corners passed on the way.
            for(std::size_t k = 1; k <= border.size(); ++k)
            {
                const auto corner = (std::size_t(std::floor(exit)) + k) % border.size();
                const float distance = forward_distance(exit, float(corner), count);
                if(distance <= same_place)
                {
                    continue;
                }
                if(distance >= next_distance - same_place)
                {
                    break;
                }
                if(loop.back() != border_ids[corner])
                {
                    loop.push_back(border_ids[corner]);
                }
            }
            if(next == first)
            {
                closed = true;
                break;
            }
            current = next;
        }
        while(loop.size() > 1 && loop.front() == loop.back())
        {
            loop.pop_back();
        }
        if(closed && loop.size() >= 3)
        {
            loops.push_back(std::move(loop));
        }
        else
        {
            ++broken;
        }
    }
    return loops;
}

/// The loops that close one face of the cell.
auto find_face_loops(const cut_surface& surface,
                     const polyhedron_face& face,
                     const std::vector<std::pair<std::uint32_t, std::uint32_t>>& segments,
                     bool has_coplanar_polygon,
                     const triangle_tree* inside_tree,
                     corner_positions& corners,
                     float epsilon,
                     std::uint32_t& broken) -> face_loops
{
    face_loops result;
    math::vec3 u;
    math::vec3 v;
    plane_basis(face.plane.normal, u, v);
    std::vector<math::vec2> border;
    std::vector<std::uint32_t> border_ids;
    for(const auto& corner : face.corners)
    {
        border.emplace_back(math::dot(corner, u), math::dot(corner, v));
        border_ids.push_back(corners.get(corner));
    }

    const auto outlines = chain_outlines(segments, broken);
    std::vector<outline> open_outlines;
    for(const auto& item : outlines)
    {
        if(!item.closed)
        {
            open_outlines.push_back(item);
            continue;
        }
        std::vector<polygon_point> points;
        for(const auto id : item.points)
        {
            const auto& position = surface.positions[id];
            points.push_back({math::vec2(math::dot(position, u), math::dot(position, v)), id});
        }
        if(signed_area_2x(points) > 0.0f)
        {
            result.outers.push_back(item.points);
        }
        else
        {
            result.holes.push_back(item.points);
        }
    }
    if(!open_outlines.empty())
    {
        auto joined = close_along_border(open_outlines, border, border_ids, surface, u, v, broken);
        result.outers.insert(result.outers.end(), joined.begin(), joined.end());
        return result;
    }
    if(!result.outers.empty())
    {
        return result;
    }
    // No outline reaches the border: the face is solid around its holes, or solid or empty as a whole.
    bool solid = !result.holes.empty();
    if(!solid && segments.empty() && !has_coplanar_polygon && inside_tree != nullptr)
    {
        math::vec3 middle(0.0f);
        for(const auto& corner : face.corners)
        {
            middle += corner;
        }
        middle /= float(face.corners.size());
        solid = inside_tree->contains(middle - face.plane.normal * (epsilon * 20.0f));
    }
    if(solid)
    {
        result.outers.push_back(border_ids);
    }
    return result;
}

/// Triangulates @p loops on @p plane and adds them to @p surface as faces the cut opened. Returns the loops it could
/// not triangulate whole.
auto add_face_caps(cut_surface& surface,
                   const face_loops& loops,
                   const cell_plane& plane,
                   const clip_settings& settings) -> std::uint32_t
{
    math::vec3 u;
    math::vec3 v;
    plane_basis(plane.normal, u, v);
    auto to_points = [&](const std::vector<std::uint32_t>& ids)
    {
        std::vector<polygon_point> points;
        points.reserve(ids.size());
        for(const auto id : ids)
        {
            const auto& position = surface.positions[id];
            points.push_back({math::vec2(math::dot(position, u), math::dot(position, v)), id});
        }
        return points;
    };

    std::vector<std::vector<polygon_point>> outers;
    std::vector<float> outer_areas;
    for(const auto& ids : loops.outers)
    {
        auto points = to_points(ids);
        const float area = signed_area_2x(points);
        if(area > settings.epsilon * settings.epsilon)
        {
            outers.push_back(std::move(points));
            outer_areas.push_back(area);
        }
    }
    std::uint32_t failed = 0;
    std::vector<std::vector<std::vector<polygon_point>>> holes_of(outers.size());
    for(const auto& ids : loops.holes)
    {
        auto hole = to_points(ids);
        if(std::abs(signed_area_2x(hole)) <= settings.epsilon * settings.epsilon)
        {
            continue;
        }
        std::size_t owner = outers.size();
        for(std::size_t i = 0; i < outers.size(); ++i)
        {
            const bool smaller = owner == outers.size() || outer_areas[i] < outer_areas[owner];
            if(smaller && loop_contains(outers[i], hole.front().position))
            {
                owner = i;
            }
        }
        if(owner == outers.size())
        {
            ++failed;
            continue;
        }
        holes_of[owner].push_back(std::move(hole));
    }

    std::unordered_map<std::uint32_t, std::uint32_t> cap_vertices;
    const float uv_scale = std::max(settings.interior_uv_scale, 1e-4f);
    auto cap_vertex = [&](std::uint32_t position_id) -> std::uint32_t
    {
        if(const auto found = cap_vertices.find(position_id); found != cap_vertices.end())
        {
            return found->second;
        }
        const auto& position = surface.positions[position_id];
        vertex made;
        made.position = position;
        made.normal = plane.normal;
        made.tangent = math::vec4(u, 1.0f);
        made.uv0 = math::vec2(math::dot(position, u), math::dot(position, v)) / uv_scale;
        made.uv1 = made.uv0;
        made.color = math::vec4(1.0f);
        const auto index = std::uint32_t(surface.vertices.size());
        surface.vertices.push_back(made);
        surface.vertex_positions.push_back(position_id);
        cap_vertices.emplace(position_id, index);
        return index;
    };

    std::vector<std::uint32_t> triangles;
    for(std::size_t i = 0; i < outers.size(); ++i)
    {
        triangles.clear();
        if(!triangulate_polygon(outers[i], holes_of[i], triangles))
        {
            ++failed;
        }
        for(std::size_t t = 0; t + 2 < triangles.size(); t += 3)
        {
            cut_surface::polygon cap;
            cap.corners = {cap_vertex(triangles[t]), cap_vertex(triangles[t + 1]), cap_vertex(triangles[t + 2])};
            cap.material = settings.interior_material;
            cap.plane_key = plane.key;
            cap.is_cap = true;
            surface.polygons.push_back(std::move(cap));
        }
    }
    return failed;
}

/// The root of @p id in a union-find forest, compressing the path.
auto find_root(std::vector<std::uint32_t>& parents, std::uint32_t id) -> std::uint32_t
{
    while(parents[id] != id)
    {
        parents[id] = parents[parents[id]];
        id = parents[id];
    }
    return id;
}

} // namespace fracture_surface_detail

void clip_surface(cut_surface& surface, const cell_plane& plane, float epsilon)
{
    using namespace fracture_surface_detail;
    std::vector<float> distances(surface.positions.size());
    float highest = -std::numeric_limits<float>::max();
    for(std::size_t i = 0; i < surface.positions.size(); ++i)
    {
        distances[i] = plane_distance(plane, surface.positions[i]);
        highest = std::max(highest, distances[i]);
    }
    if(highest <= epsilon)
    {
        return;
    }

    edge_cutter cutter(surface, distances);
    std::vector<cut_surface::polygon> kept;
    kept.reserve(surface.polygons.size());
    for(auto& polygon : surface.polygons)
    {
        bool any_outside = false;
        bool any_inside = false;
        bool all_on_plane = true;
        for(const auto corner : polygon.corners)
        {
            const float distance = distances[surface.vertex_positions[corner]];
            any_outside = any_outside || distance > epsilon;
            any_inside = any_inside || distance < -epsilon;
            all_on_plane = all_on_plane && std::abs(distance) <= epsilon;
        }
        if(!any_outside)
        {
            // A face lying on the plane stays when it looks out of the cell, where a cap would have gone.
            if(all_on_plane && math::dot(polygon_normal(surface, polygon), plane.normal) < 0.0f)
            {
                continue;
            }
            kept.push_back(std::move(polygon));
            continue;
        }
        if(!any_inside)
        {
            continue;
        }
        std::vector<std::uint32_t> corners;
        const auto count = polygon.corners.size();
        for(std::size_t i = 0; i < count; ++i)
        {
            const auto a = polygon.corners[i];
            const auto b = polygon.corners[(i + 1) % count];
            const float da = distances[surface.vertex_positions[a]];
            const float db = distances[surface.vertex_positions[b]];
            if(da <= epsilon)
            {
                corners.push_back(a);
            }
            const bool crosses = (da < -epsilon && db > epsilon) || (da > epsilon && db < -epsilon);
            if(crosses)
            {
                corners.push_back(cutter.cut(a, b));
            }
        }
        // Corners at one position (a cut through a corner) would make a zero-length edge.
        std::vector<std::uint32_t> distinct;
        for(const auto corner : corners)
        {
            if(distinct.empty() || surface.vertex_positions[distinct.back()] != surface.vertex_positions[corner])
            {
                distinct.push_back(corner);
            }
        }
        while(distinct.size() > 1 &&
              surface.vertex_positions[distinct.front()] == surface.vertex_positions[distinct.back()])
        {
            distinct.pop_back();
        }
        if(distinct.size() < 3)
        {
            continue;
        }
        polygon.corners = std::move(distinct);
        kept.push_back(std::move(polygon));
    }
    surface.polygons.swap(kept);
}

auto add_cell_caps(cut_surface& surface,
                   const convex_polyhedron& cell,
                   const triangle_tree* inside_tree,
                   const clip_settings& settings) -> std::uint32_t
{
    using namespace fracture_surface_detail;
    const float epsilon = settings.epsilon;
    const auto& faces = cell.faces();
    const auto open_edges = collect_open_edges(surface);

    // Each open edge belongs to the cell face it lies on; open edges on no face are the source mesh's own holes.
    std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> segments_of_face(faces.size());
    for(const auto& edge : open_edges)
    {
        const auto& a = surface.positions[edge.first];
        const auto& b = surface.positions[edge.second];
        for(std::size_t f = 0; f < faces.size(); ++f)
        {
            if(std::abs(plane_distance(faces[f].plane, a)) <= epsilon &&
               std::abs(plane_distance(faces[f].plane, b)) <= epsilon)
            {
                segments_of_face[f].push_back(edge);
                break;
            }
        }
    }
    std::vector<std::uint8_t> has_coplanar(faces.size(), 0);
    for(const auto& polygon : surface.polygons)
    {
        for(std::size_t f = 0; f < faces.size(); ++f)
        {
            const bool on_face = std::all_of(polygon.corners.begin(),
                                             polygon.corners.end(),
                                             [&](std::uint32_t corner)
                                             {
                                                 const auto& position = surface.positions[surface.vertex_positions[corner]];
                                                 return std::abs(plane_distance(faces[f].plane, position)) <= epsilon;
                                             });
            if(on_face)
            {
                has_coplanar[f] = 1;
            }
        }
    }

    corner_positions corners(surface, epsilon);
    std::uint32_t failed = 0;
    for(std::size_t f = 0; f < faces.size(); ++f)
    {
        // The box the cells start from lies beyond the mesh: nothing to close there.
        if(faces[f].plane.key == 0)
        {
            continue;
        }
        const auto loops = find_face_loops(surface,
                                           faces[f],
                                           segments_of_face[f],
                                           has_coplanar[f] != 0,
                                           inside_tree,
                                           corners,
                                           epsilon,
                                           failed);
        failed += add_face_caps(surface, loops, faces[f].plane, settings);
    }
    return failed;
}

auto split_into_pieces(const cut_surface& surface, std::uint32_t chunk, bool clockwise) -> std::vector<cut_piece>
{
    using namespace fracture_surface_detail;
    std::vector<std::uint32_t> parents(surface.positions.size());
    std::iota(parents.begin(), parents.end(), std::uint32_t(0));
    for(const auto& polygon : surface.polygons)
    {
        const auto first = find_root(parents, surface.vertex_positions[polygon.corners.front()]);
        for(std::size_t i = 1; i < polygon.corners.size(); ++i)
        {
            const auto other = find_root(parents, surface.vertex_positions[polygon.corners[i]]);
            if(other != first)
            {
                parents[other] = first;
            }
        }
    }

    // Pieces in the order their first polygon comes, so the same surface splits the same way every time.
    std::unordered_map<std::uint32_t, std::size_t> piece_of_root;
    std::vector<std::vector<std::size_t>> polygons_of_piece;
    for(std::size_t i = 0; i < surface.polygons.size(); ++i)
    {
        const auto root = find_root(parents, surface.vertex_positions[surface.polygons[i].corners.front()]);
        const auto [found, inserted] = piece_of_root.emplace(root, polygons_of_piece.size());
        if(inserted)
        {
            polygons_of_piece.emplace_back();
        }
        polygons_of_piece[found->second].push_back(i);
    }

    std::vector<cut_piece> pieces;
    pieces.reserve(polygons_of_piece.size());
    for(const auto& polygon_list : polygons_of_piece)
    {
        cut_piece made;
        auto& data = made.data;
        data.chunk = chunk;
        std::unordered_map<std::uint32_t, std::uint32_t> vertex_remap;
        std::unordered_map<std::uint32_t, std::uint8_t> seen_positions;
        std::map<std::uint64_t, int> edge_counts;
        auto local_vertex = [&](std::uint32_t id) -> std::uint32_t
        {
            const auto [found, inserted] = vertex_remap.emplace(id, std::uint32_t(data.vertices.size()));
            if(inserted)
            {
                data.vertices.push_back(surface.vertices[id]);
                const auto position_id = surface.vertex_positions[id];
                if(seen_positions.emplace(position_id, 1).second)
                {
                    data.hull_points.push_back(surface.positions[position_id]);
                }
            }
            return found->second;
        };

        math::bbox bounds;
        const math::vec3 reference = surface.positions[surface.vertex_positions[surface.polygons[polygon_list.front()]
                                                                                    .corners.front()]];
        double volume_6 = 0.0;
        math::dvec3 weighted_center(0.0);
        for(const auto index : polygon_list)
        {
            const auto& polygon = surface.polygons[index];
            const auto count = polygon.corners.size();
            for(std::size_t i = 0; i < count; ++i)
            {
                const auto a = surface.vertex_positions[polygon.corners[i]];
                const auto b = surface.vertex_positions[polygon.corners[(i + 1) % count]];
                if(a != b)
                {
                    ++edge_counts[pair_key(a, b)];
                }
            }
            for(std::size_t i = 1; i + 1 < count; ++i)
            {
                const std::array<std::uint32_t, 3> corners{polygon.corners[0], polygon.corners[i], polygon.corners[i + 1]};
                const auto& pa = surface.positions[surface.vertex_positions[corners[0]]];
                const auto& pb = surface.positions[surface.vertex_positions[corners[1]]];
                const auto& pc = surface.positions[surface.vertex_positions[corners[2]]];
                const math::dvec3 da(pa - reference);
                const math::dvec3 db(pb - reference);
                const math::dvec3 dc(pc - reference);
                const double tetra = math::dot(da, math::cross(db, dc));
                volume_6 += tetra;
                weighted_center += (da + db + dc) * (tetra / 4.0);
                bounds.add_point(pa);
                bounds.add_point(pb);
                bounds.add_point(pc);

                const auto la = local_vertex(corners[0]);
                const auto lb = local_vertex(corners[1]);
                const auto lc = local_vertex(corners[2]);
                data.indices.push_back(la);
                data.indices.push_back(clockwise ? lc : lb);
                data.indices.push_back(clockwise ? lb : lc);
                data.triangle_materials.push_back(polygon.material);
                if(polygon.is_cap)
                {
                    const auto normal = math::cross(pb - pa, pc - pa);
                    const float length = math::length(normal);
                    if(length > 0.0f)
                    {
                        made.caps.push_back({polygon.plane_key, normal / length, {pa, pb, pc}});
                    }
                }
            }
        }
        if(data.indices.empty())
        {
            continue;
        }
        data.closed = std::all_of(edge_counts.begin(),
                                  edge_counts.end(),
                                  [&](const auto& entry)
                                  {
                                      const auto a = std::uint32_t(entry.first >> 32);
                                      const auto b = std::uint32_t(entry.first & 0xFFFFFFFFu);
                                      const auto reverse = edge_counts.find(pair_key(b, a));
                                      return reverse != edge_counts.end() && reverse->second == entry.second;
                                  });
        data.volume = float(volume_6 / 6.0);
        data.center_of_mass =
            volume_6 > 0.0 ? reference + math::vec3(weighted_center / volume_6) : bounds.get_center();
        data.bounds_min = bounds.min;
        data.bounds_max = bounds.max;
        pieces.push_back(std::move(made));
    }
    return pieces;
}

} // namespace unravel::fracture
