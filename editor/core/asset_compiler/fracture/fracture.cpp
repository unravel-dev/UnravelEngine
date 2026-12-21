#include "fracture.h"

#include "fracture_cells.h"
#include "fracture_geometry.h"
#include "fracture_surface.h"

#include <concurrency/parallel.h>

#include <logging/logging.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <queue>
#include <unordered_map>

namespace unravel::fracture
{
// Named, not anonymous: a unity build joins sources and their anonymous namespaces.
namespace fracture_detail
{

/// The source mesh with its positions welded: triangles index welded positions for topology and vertices for
/// attributes.
struct welded_mesh
{
    std::vector<math::vec3> positions;
    /// The welded position of each source vertex.
    std::vector<std::uint32_t> vertex_positions;
    /// Each triangle's welded positions, counter-clockwise about its outward normal.
    std::vector<std::array<std::uint32_t, 3>> triangles;
    /// Each triangle's source vertices, in the same order as triangles.
    std::vector<std::array<std::uint32_t, 3>> triangle_vertices;
    std::vector<std::uint32_t> triangle_materials;
    /// Whether the source turns its triangles clockwise about their outward normal.
    bool clockwise{false};
    std::uint32_t open_edges{0};
    math::bbox bounds;
};

auto grid_key(const math::vec3& point, float cell_size) -> std::array<std::int64_t, 3>
{
    return {std::int64_t(std::floor(point.x / cell_size)),
            std::int64_t(std::floor(point.y / cell_size)),
            std::int64_t(std::floor(point.z / cell_size))};
}

auto hash_grid_key(const std::array<std::int64_t, 3>& key) -> std::uint64_t
{
    return std::uint64_t(key[0]) * 0x9E3779B97F4A7C15ull ^ std::uint64_t(key[1]) * 0xC2B2AE3D27D4EB4Full ^
           std::uint64_t(key[2]) * 0x165667B19E3779F9ull;
}

/// Positions closer than @p tolerance become one, so the surface's topology is known across texture seams.
auto weld_positions(const source_mesh& mesh, float tolerance, welded_mesh& out) -> void
{
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid;
    out.vertex_positions.resize(mesh.vertices.size());
    for(std::size_t v = 0; v < mesh.vertices.size(); ++v)
    {
        const auto& point = mesh.vertices[v].position;
        const auto key = grid_key(point, tolerance);
        std::uint32_t match = std::numeric_limits<std::uint32_t>::max();
        for(std::int64_t dx = -1; dx <= 1 && match == std::numeric_limits<std::uint32_t>::max(); ++dx)
        {
            for(std::int64_t dy = -1; dy <= 1 && match == std::numeric_limits<std::uint32_t>::max(); ++dy)
            {
                for(std::int64_t dz = -1; dz <= 1 && match == std::numeric_limits<std::uint32_t>::max(); ++dz)
                {
                    const auto found = grid.find(hash_grid_key({key[0] + dx, key[1] + dy, key[2] + dz}));
                    if(found == grid.end())
                    {
                        continue;
                    }
                    for(const auto candidate : found->second)
                    {
                        if(math::distance(out.positions[candidate], point) <= tolerance)
                        {
                            match = candidate;
                            break;
                        }
                    }
                }
            }
        }
        if(match == std::numeric_limits<std::uint32_t>::max())
        {
            match = std::uint32_t(out.positions.size());
            out.positions.push_back(point);
            grid[hash_grid_key(key)].push_back(match);
        }
        out.vertex_positions[v] = match;
    }
}

/// Whether the source turns its triangles clockwise about their outward normal, by the vote of its vertex normals.
auto detect_clockwise(const source_mesh& mesh) -> bool
{
    std::int64_t votes = 0;
    for(std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
    {
        const auto& a = mesh.vertices[mesh.indices[t]];
        const auto& b = mesh.vertices[mesh.indices[t + 1]];
        const auto& c = mesh.vertices[mesh.indices[t + 2]];
        const auto geometric = math::cross(b.position - a.position, c.position - a.position);
        const float agreement = math::dot(geometric, a.normal + b.normal + c.normal);
        if(agreement > 0.0f)
        {
            ++votes;
        }
        else if(agreement < 0.0f)
        {
            --votes;
        }
    }
    return votes < 0;
}

auto weld_mesh(const source_mesh& mesh, float tolerance) -> welded_mesh
{
    welded_mesh out;
    weld_positions(mesh, tolerance, out);
    out.clockwise = detect_clockwise(mesh);
    std::map<std::uint64_t, int> edges;
    for(std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
    {
        std::array<std::uint32_t, 3> vertices{mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
        if(out.clockwise)
        {
            std::swap(vertices[1], vertices[2]);
        }
        const std::array<std::uint32_t, 3> positions{out.vertex_positions[vertices[0]],
                                                     out.vertex_positions[vertices[1]],
                                                     out.vertex_positions[vertices[2]]};
        if(positions[0] == positions[1] || positions[1] == positions[2] || positions[0] == positions[2])
        {
            continue;
        }
        out.triangles.push_back(positions);
        out.triangle_vertices.push_back(vertices);
        const auto triangle_index = t / 3;
        out.triangle_materials.push_back(triangle_index < mesh.triangle_materials.size()
                                             ? mesh.triangle_materials[triangle_index]
                                             : 0u);
        for(int e = 0; e < 3; ++e)
        {
            const auto a = positions[std::size_t(e)];
            const auto b = positions[std::size_t((e + 1) % 3)];
            ++edges[(std::uint64_t(a) << 32) | b];
        }
    }
    for(const auto& [key, count] : edges)
    {
        const auto a = std::uint32_t(key >> 32);
        const auto b = std::uint32_t(key & 0xFFFFFFFFu);
        const auto reverse = edges.find((std::uint64_t(b) << 32) | a);
        if(reverse == edges.end() || reverse->second != count)
        {
            ++out.open_edges;
        }
    }
    for(const auto& position : out.positions)
    {
        out.bounds.add_point(position);
    }
    return out;
}

/// @p bounds grown by @p margin on every side.
auto inflated(math::bbox bounds, float margin) -> math::bbox
{
    bounds.inflate(margin);
    return bounds;
}

/// The part of the mesh inside @p region as a surface to cut: the triangles whose bounds touch it.
auto gather_surface(const source_mesh& mesh,
                    const welded_mesh& welded,
                    const triangle_tree& tree,
                    const math::bbox& region) -> cut_surface
{
    std::vector<std::uint32_t> triangles;
    tree.query(region, triangles);
    std::sort(triangles.begin(), triangles.end());

    cut_surface surface;
    std::unordered_map<std::uint32_t, std::uint32_t> position_remap;
    std::unordered_map<std::uint32_t, std::uint32_t> vertex_remap;
    for(const auto triangle : triangles)
    {
        cut_surface::polygon polygon;
        polygon.material = welded.triangle_materials[triangle];
        for(int corner = 0; corner < 3; ++corner)
        {
            const auto source_vertex = welded.triangle_vertices[triangle][std::size_t(corner)];
            const auto [found, inserted] = vertex_remap.emplace(source_vertex, std::uint32_t(surface.vertices.size()));
            if(inserted)
            {
                const auto source_position = welded.vertex_positions[source_vertex];
                const auto [position, position_inserted] =
                    position_remap.emplace(source_position, std::uint32_t(surface.positions.size()));
                if(position_inserted)
                {
                    surface.positions.push_back(welded.positions[source_position]);
                }
                auto copy = mesh.vertices[source_vertex];
                copy.position = welded.positions[source_position];
                surface.vertices.push_back(copy);
                surface.vertex_positions.push_back(position->second);
            }
            polygon.corners.push_back(found->second);
        }
        surface.polygons.push_back(std::move(polygon));
    }
    return surface;
}

/// The bonds between pieces: the overlap of their cut faces on each plane, from the two sides.
auto find_bonds(const std::vector<cut_piece>& pieces, float min_area) -> std::vector<bond>
{
    // Every cap triangle by plane, then by piece.
    std::map<std::uint64_t, std::map<std::uint32_t, std::vector<const cap_triangle*>>> caps_by_plane;
    for(std::uint32_t p = 0; p < pieces.size(); ++p)
    {
        for(const auto& cap : pieces[p].caps)
        {
            if(cap.key != 0)
            {
                caps_by_plane[cap.key][p].push_back(&cap);
            }
        }
    }

    struct accumulated
    {
        double area{0.0};
        math::dvec3 weighted_centroid{0.0};
        math::vec3 normal{0.0f};
    };
    std::map<std::uint64_t, accumulated> found;

    for(const auto& [key, by_piece] : caps_by_plane)
    {
        if(by_piece.size() < 2)
        {
            continue;
        }
        const auto reference_normal = by_piece.begin()->second.front()->normal;
        math::vec3 u;
        math::vec3 v;
        plane_basis(reference_normal, u, v);
        const float offset = math::dot(reference_normal, by_piece.begin()->second.front()->corners[0]);

        struct side_caps
        {
            std::uint32_t piece{0};
            std::vector<std::array<math::vec2, 3>> triangles;
            math::bbox bounds;
        };
        std::vector<side_caps> front;
        std::vector<side_caps> back;
        for(const auto& [piece_index, caps] : by_piece)
        {
            side_caps facing_front;
            side_caps facing_back;
            facing_front.piece = piece_index;
            facing_back.piece = piece_index;
            for(const auto* cap : caps)
            {
                auto& side = math::dot(cap->normal, reference_normal) > 0.0f ? facing_front : facing_back;
                std::array<math::vec2, 3> flat{};
                for(std::size_t i = 0; i < 3; ++i)
                {
                    flat[i] = math::vec2(math::dot(cap->corners[i], u), math::dot(cap->corners[i], v));
                    side.bounds.add_point(math::vec3(flat[i], 0.0f));
                }
                side.triangles.push_back(flat);
            }
            if(!facing_front.triangles.empty())
            {
                front.push_back(std::move(facing_front));
            }
            if(!facing_back.triangles.empty())
            {
                back.push_back(std::move(facing_back));
            }
        }

        for(const auto& a : front)
        {
            for(const auto& b : back)
            {
                if(a.piece == b.piece || !a.bounds.intersect(b.bounds))
                {
                    continue;
                }
                double area = 0.0;
                math::dvec2 weighted(0.0);
                for(const auto& ta : a.triangles)
                {
                    for(const auto& tb : b.triangles)
                    {
                        const auto overlap = triangle_overlap(ta, tb);
                        area += overlap.area;
                        weighted += math::dvec2(overlap.centroid) * double(overlap.area);
                    }
                }
                if(area <= 0.0)
                {
                    continue;
                }
                const auto centroid_2d = weighted / area;
                const math::dvec3 centroid = math::dvec3(reference_normal) * double(offset) +
                                             math::dvec3(u) * centroid_2d.x + math::dvec3(v) * centroid_2d.y;
                const std::uint32_t low = std::min(a.piece, b.piece);
                const std::uint32_t high = std::max(a.piece, b.piece);
                auto& entry = found[(std::uint64_t(low) << 32) | high];
                entry.area += area;
                entry.weighted_centroid += centroid * area;
                // The front side's caps face along the reference normal, towards the back side.
                const auto normal_from_low = low == a.piece ? reference_normal : -reference_normal;
                entry.normal += normal_from_low * float(area);
            }
        }
    }

    std::vector<bond> bonds;
    for(const auto& [pair, entry] : found)
    {
        if(entry.area < double(min_area))
        {
            continue;
        }
        bond made;
        made.a = std::uint32_t(pair >> 32);
        made.b = std::uint32_t(pair & 0xFFFFFFFFu);
        made.area = float(entry.area);
        made.centroid = math::vec3(entry.weighted_centroid / entry.area);
        const float normal_length = math::length(entry.normal);
        made.normal = normal_length > 0.0f ? entry.normal / normal_length : math::vec3(0.0f, 1.0f, 0.0f);
        bonds.push_back(made);
    }
    return bonds;
}

/// Joins @p from into @p into: geometry, mass, bounds and caps.
void join_piece(cut_piece& into, cut_piece& from)
{
    auto& a = into.data;
    auto& b = from.data;
    const auto offset = std::uint32_t(a.vertices.size());
    a.vertices.insert(a.vertices.end(), b.vertices.begin(), b.vertices.end());
    for(const auto index : b.indices)
    {
        a.indices.push_back(index + offset);
    }
    a.triangle_materials.insert(a.triangle_materials.end(), b.triangle_materials.begin(), b.triangle_materials.end());
    a.hull_points.insert(a.hull_points.end(), b.hull_points.begin(), b.hull_points.end());
    const float total = a.volume + b.volume;
    if(total > 0.0f)
    {
        a.center_of_mass = (a.center_of_mass * a.volume + b.center_of_mass * b.volume) / total;
    }
    a.volume = total;
    a.bounds_min = math::min(a.bounds_min, b.bounds_min);
    a.bounds_max = math::max(a.bounds_max, b.bounds_max);
    a.closed = a.closed && b.closed;
    into.caps.insert(into.caps.end(), from.caps.begin(), from.caps.end());
    from = {};
}

/// Joins pieces smaller than @p min_volume into the neighbour they share the largest face with, smallest first.
/// Returns how many joined.
auto merge_small_pieces(std::vector<cut_piece>& pieces, std::vector<bond>& bonds, float min_volume) -> std::uint32_t
{
    if(min_volume <= 0.0f)
    {
        return 0;
    }
    std::vector<std::uint32_t> owner(pieces.size());
    std::iota(owner.begin(), owner.end(), std::uint32_t(0));
    auto resolve = [&](std::uint32_t index)
    {
        while(owner[index] != index)
        {
            index = owner[index];
        }
        return index;
    };

    // Each piece's neighbours and the face area it shares with each, kept up to date as pieces join.
    std::vector<std::map<std::uint32_t, float>> neighbours(pieces.size());
    for(const auto& item : bonds)
    {
        neighbours[item.a][item.b] += item.area;
        neighbours[item.b][item.a] += item.area;
    }
    using candidate = std::pair<float, std::uint32_t>;
    std::priority_queue<candidate, std::vector<candidate>, std::greater<candidate>> smallest_first;
    for(std::uint32_t p = 0; p < pieces.size(); ++p)
    {
        if(pieces[p].data.volume < min_volume)
        {
            smallest_first.emplace(pieces[p].data.volume, p);
        }
    }

    std::uint32_t merged = 0;
    while(!smallest_first.empty())
    {
        const auto [volume, p] = smallest_first.top();
        smallest_first.pop();
        // A piece that joined another, or grew since it was queued, is stale here.
        if(owner[p] != p || pieces[p].data.volume != volume || neighbours[p].empty())
        {
            continue;
        }
        std::uint32_t target = neighbours[p].begin()->first;
        float best_area = -1.0f;
        for(const auto& [other, area] : neighbours[p])
        {
            if(area > best_area)
            {
                best_area = area;
                target = other;
            }
        }
        join_piece(pieces[target], pieces[p]);
        owner[p] = target;
        ++merged;
        for(const auto& [other, area] : neighbours[p])
        {
            neighbours[other].erase(p);
            if(other != target)
            {
                neighbours[target][other] += area;
                neighbours[other][target] += area;
            }
        }
        neighbours[p].clear();
        if(pieces[target].data.volume < min_volume)
        {
            smallest_first.emplace(pieces[target].data.volume, target);
        }
    }
    if(merged == 0)
    {
        return 0;
    }

    // Renumber the pieces that are left and the bonds between them, adding up bonds that now join the same pair.
    std::vector<std::uint32_t> new_index(pieces.size(), std::numeric_limits<std::uint32_t>::max());
    std::vector<cut_piece> kept;
    for(std::uint32_t p = 0; p < pieces.size(); ++p)
    {
        if(owner[p] == p)
        {
            new_index[p] = std::uint32_t(kept.size());
            kept.push_back(std::move(pieces[p]));
        }
    }
    std::map<std::uint64_t, bond> combined;
    for(const auto& item : bonds)
    {
        const auto a = new_index[resolve(item.a)];
        const auto b = new_index[resolve(item.b)];
        if(a == b)
        {
            continue;
        }
        const auto low = std::min(a, b);
        const auto high = std::max(a, b);
        const auto normal = a == low ? item.normal : -item.normal;
        auto [entry, inserted] = combined.emplace((std::uint64_t(low) << 32) | high, bond{});
        auto& out = entry->second;
        if(inserted)
        {
            out = item;
            out.a = low;
            out.b = high;
            out.normal = normal;
            continue;
        }
        const float total = out.area + item.area;
        out.centroid = (out.centroid * out.area + item.centroid * item.area) / total;
        const auto summed = out.normal * out.area + normal * item.area;
        const float length = math::length(summed);
        out.normal = length > 0.0f ? summed / length : out.normal;
        out.area = total;
    }
    bonds.clear();
    for(const auto& [key, item] : combined)
    {
        bonds.push_back(item);
    }
    pieces.swap(kept);
    return merged;
}

/// @p direction made one meter long; @p fallback when it has no length.
auto normalize_or(const math::vec3& direction, const math::vec3& fallback) -> math::vec3
{
    const float length = math::length(direction);
    return length > 1e-12f ? direction / length : fallback;
}

auto scale_source(const source_mesh& mesh, const math::vec3& scale) -> source_mesh
{
    source_mesh out = mesh;
    for(auto& item : out.vertices)
    {
        item = scale_vertex(item, scale);
    }
    return out;
}

/// Brings a cut made of the mesh stretched by @p scale back into the mesh's own space. A face's area changes by the
/// inverse scale's determinant times how far the scale stretches its normal.
void unscale_result(result& cut, const math::vec3& scale)
{
    const math::vec3 inverse = 1.0f / scale;
    const float volume_scale = inverse.x * inverse.y * inverse.z;
    for(auto& item : cut.pieces)
    {
        for(auto& v : item.vertices)
        {
            v = scale_vertex(v, inverse);
        }
        for(auto& point : item.hull_points)
        {
            point *= inverse;
        }
        item.center_of_mass *= inverse;
        item.volume *= volume_scale;
        item.bounds_min *= inverse;
        item.bounds_max *= inverse;
    }
    for(auto& item : cut.bonds)
    {
        const math::vec3 stretched = item.normal * scale;
        const float stretch = math::length(stretched);
        item.area *= volume_scale * stretch;
        item.normal = stretch > 0.0f ? stretched / stretch : item.normal;
        item.centroid *= inverse;
    }
}

/// The lengths a cut measures by, from the size of the mesh.
struct cut_lengths
{
    /// The diagonal of the mesh's bounds, meters.
    float diagonal{0.0f};
    /// Points closer than this are one.
    float epsilon{0.0f};
    /// A closed piece that holds no more than this, cubic meters, is a sliver a cut left where it grazed a face.
    float sliver_volume{0.0f};
    /// Two pieces that share less face than this, square meters, have no bond.
    float min_bond_area{0.0f};
};

/// The lengths a cut of @p mesh measures by.
auto measure_mesh(const source_mesh& mesh) -> cut_lengths
{
    math::bbox bounds;
    for(const auto& item : mesh.vertices)
    {
        bounds.add_point(item.position);
    }
    cut_lengths lengths;
    lengths.diagonal = std::max(math::length(bounds.get_dimensions()), 1e-4f);
    lengths.epsilon = std::max(lengths.diagonal * 1e-5f, 1e-7f);
    lengths.sliver_volume = std::max(lengths.diagonal * lengths.diagonal * lengths.diagonal * 1e-9f, 1e-12f);
    lengths.min_bond_area = std::max(lengths.diagonal * lengths.diagonal * 1e-7f, 1e-10f);
    return lengths;
}

/// Records in @p out the source's edges with a face on one side only, with a warning when it has any.
void report_open_edges(const welded_mesh& welded, result& out)
{
    out.open_edge_count = welded.open_edges;
    if(welded.open_edges > 0)
    {
        out.warnings.push_back(fmt::format("The model is not closed: {} edges have a face on one side only. Cut faces "
                                           "may leave gaps, and pieces may weigh less or more than their size.",
                                           welded.open_edges));
    }
}

/// The space the cells are laid out in: the welded mesh's bounds, a margin around them for the box the cells start
/// from, and @p tree for inside tests when the mesh is closed.
auto make_cell_space(const welded_mesh& welded, const triangle_tree& tree, const cut_lengths& lengths) -> cell_space
{
    cell_space space;
    space.bounds = welded.bounds;
    space.cell_box = inflated(welded.bounds, lengths.diagonal * 0.01f + lengths.epsilon * 10.0f);
    space.tree = &tree;
    space.closed = welded.open_edges == 0;
    space.epsilon = lengths.epsilon;
    return space;
}

/// How the cells cut the surface: at the mesh's tolerance, opening faces of the slot after the mesh's last.
auto make_clip_settings(const source_mesh& mesh, const destructible_recipe& recipe, const cut_lengths& lengths)
    -> clip_settings
{
    clip_settings settings;
    settings.epsilon = lengths.epsilon;
    settings.interior_uv_scale = recipe.interior_uv_scale;
    settings.interior_material = mesh.material_count;
    return settings;
}

/// What cutting the mesh by each cell gave, in cell order.
struct cell_cuts
{
    /// The pieces of each cell.
    std::vector<std::vector<cut_piece>> pieces;
    /// The cut outlines each cell could not close with a face.
    std::vector<std::uint32_t> open_outlines;
};

/// The pieces of the mesh inside @p item: the part of the surface near the cell, clipped by each of the cell's cut
/// faces and closed with a face on each. Writes to @p open_outlines the outlines it could not close.
auto cut_cell(const source_mesh& mesh,
              const welded_mesh& welded,
              const cell_space& space,
              const cell& item,
              const clip_settings& settings,
              std::uint32_t& open_outlines) -> std::vector<cut_piece>
{
    auto surface = gather_surface(mesh, welded, *space.tree, inflated(item.shape.bounds(), settings.epsilon * 4.0f));
    for(const auto& face : item.shape.faces())
    {
        if(face.plane.key != 0)
        {
            clip_surface(surface, face.plane, settings.epsilon);
        }
    }
    open_outlines = add_cell_caps(surface, item.shape, space.closed ? space.tree : nullptr, settings);
    if(surface.polygons.empty())
    {
        return {};
    }
    return split_into_pieces(surface, item.chunk, welded.clockwise);
}

/// Cuts the mesh by every cell, on the calling thread's parallel pool.
auto cut_cells(const source_mesh& mesh,
               const welded_mesh& welded,
               const cell_space& space,
               const std::vector<cell>& cells,
               const clip_settings& settings) -> cell_cuts
{
    cell_cuts cuts;
    cuts.pieces.resize(cells.size());
    cuts.open_outlines.assign(cells.size(), 0);
    poolstl::for_each_par_if(cells.size() > 1,
                             poolstl::iota_iter<std::size_t>(0),
                             poolstl::iota_iter<std::size_t>(cells.size()),
                             [&](std::size_t c)
                             {
                                 cuts.pieces[c] =
                                     cut_cell(mesh, welded, space, cells[c], settings, cuts.open_outlines[c]);
                             });
    return cuts;
}

/// Records in @p out the cut outlines no cell could close, with a warning for a closed source: the warning about an
/// open one covers its gaps.
void report_open_outlines(const cell_cuts& cuts, result& out)
{
    out.open_cap_outlines = std::accumulate(cuts.open_outlines.begin(), cuts.open_outlines.end(), std::uint32_t(0));
    if(out.open_cap_outlines > 0 && out.open_edge_count == 0)
    {
        out.warnings.push_back(fmt::format("{} cut outlines did not close, so some cut faces are missing. A model "
                                           "whose surface crosses itself cuts this way.",
                                           out.open_cap_outlines));
    }
}

/// Every cell's pieces, in cell order, that can be a body: at least four corners, and for a closed piece more volume
/// than a sliver.
auto collect_pieces(cell_cuts& cuts, const cut_lengths& lengths) -> std::vector<cut_piece>
{
    std::vector<cut_piece> pieces;
    for(auto& cell_pieces : cuts.pieces)
    {
        for(auto& item : cell_pieces)
        {
            const bool has_volume = !item.data.closed || item.data.volume > lengths.sliver_volume;
            if(has_volume && item.data.hull_points.size() >= 4)
            {
                pieces.push_back(std::move(item));
            }
        }
    }
    return pieces;
}

/// The pieces without the cap faces that only finding their bonds needed.
auto take_piece_data(std::vector<cut_piece>& pieces) -> std::vector<piece>
{
    std::vector<piece> taken;
    taken.reserve(pieces.size());
    for(auto& item : pieces)
    {
        taken.push_back(std::move(item.data));
    }
    return taken;
}

/// Numbers the chunks @p pieces fall in from 0 with no gap, keeping their order: a chunk no piece fell in is dropped.
void number_chunks(std::vector<piece>& pieces)
{
    std::uint32_t chunk_end = 0;
    for(const auto& item : pieces)
    {
        chunk_end = std::max(chunk_end, item.chunk + 1);
    }
    std::vector<std::uint8_t> used(chunk_end, 0);
    for(const auto& item : pieces)
    {
        used[item.chunk] = 1;
    }
    std::vector<std::uint32_t> new_chunk(chunk_end, 0);
    std::uint32_t next = 0;
    for(std::uint32_t c = 0; c < chunk_end; ++c)
    {
        new_chunk[c] = next;
        next += used[c];
    }
    for(auto& item : pieces)
    {
        item.chunk = new_chunk[item.chunk];
    }
}

/// Cuts @p mesh as it is, at no cut scale.
auto cut_mesh_in_own_space(const source_mesh& mesh, const destructible_recipe& recipe) -> result
{
    result out;
    if(mesh.indices.size() < 3 || mesh.vertices.empty())
    {
        out.warnings.push_back("The model has no triangles to cut.");
        return out;
    }
    const auto lengths = measure_mesh(mesh);
    const auto welded = weld_mesh(mesh, lengths.epsilon);
    report_open_edges(welded, out);

    triangle_tree tree;
    tree.build(welded.positions, welded.triangles);
    const auto space = make_cell_space(welded, tree, lengths);
    const auto cells = make_cells(space, recipe);

    auto cuts = cut_cells(mesh, welded, space, cells, make_clip_settings(mesh, recipe, lengths));
    report_open_outlines(cuts, out);
    auto pieces = collect_pieces(cuts, lengths);

    out.bonds = find_bonds(pieces, lengths.min_bond_area);
    out.merged_piece_count = merge_small_pieces(pieces, out.bonds, recipe.min_piece_volume);
    out.pieces = take_piece_data(pieces);
    number_chunks(out.pieces);
    if(out.pieces.empty())
    {
        out.warnings.push_back("The cut made no pieces. The model may be too thin or have no closed volume.");
    }
    return out;
}

} // namespace fracture_detail

auto scale_vertex(vertex v, const math::vec3& scale) -> vertex
{
    v.position *= scale;
    v.normal = fracture_detail::normalize_or(v.normal / scale, v.normal);
    v.tangent =
        math::vec4(fracture_detail::normalize_or(math::vec3(v.tangent) * scale, math::vec3(v.tangent)), v.tangent.w);
    return v;
}

auto cut_mesh(const source_mesh& mesh, const destructible_recipe& recipe) -> result
{
    using namespace fracture_detail;
    const auto scale = recipe.get_cut_scale();
    if(scale == math::vec3(1.0f))
    {
        return cut_mesh_in_own_space(mesh, recipe);
    }
    auto cut = cut_mesh_in_own_space(scale_source(mesh, scale), recipe);
    unscale_result(cut, scale);
    return cut;
}

namespace
{
/// The cuts a limit on the pieces tries before it keeps the fewest it got.
constexpr int MAX_PIECE_LIMIT_CUTS = 4;
/// The share of the limit a cut again aims at: parts of a piece that do not touch become pieces of their own, so a
/// recipe's counts are not exactly its pieces.
constexpr float PIECE_LIMIT_AIM = 0.9f;

/// @p count times @p share, rounded, at least @p least and at most @p count.
auto scale_count(std::uint32_t count, float share, std::uint32_t least) -> std::uint32_t
{
    const auto scaled = std::uint32_t(std::max(0.0f, std::round(float(count) * share)));
    return std::min(count, std::max(least, scaled));
}

/// The sides of a brick (length, height, depth) along which a model of @p size holds more than one brick, as the
/// bricks pattern lays them: length along the longer horizontal side, height upwards. With no size known, or no side
/// holding more than one, the length and the height, as across a wall one brick deep.
auto get_brick_spans(const math::vec3& size, const math::vec3& brick) -> math::bvec3
{
    const math::vec3 extent(std::max(size.x, size.z), size.y, std::min(size.x, size.z));
    const auto spans = math::greaterThan(extent, brick * 1.001f);
    return math::any(spans) ? spans : math::bvec3(true, true, false);
}

/// The size of @p mesh's bounds, stretched by @p scale as cut_mesh cuts it.
auto get_cut_size(const source_mesh& mesh, const math::vec3& scale) -> math::vec3
{
    if(mesh.vertices.empty())
    {
        return math::vec3(0.0f);
    }
    math::vec3 low = mesh.vertices.front().position;
    math::vec3 high = low;
    for(const auto& v : mesh.vertices)
    {
        low = math::min(low, v.position);
        high = math::max(high, v.position);
    }
    return (high - low) * math::abs(scale);
}

/// Whether @p a and @p b cut the same pieces of the same model: their counts and brick sizes are the same.
auto cuts_same_pieces(const destructible_recipe& a, const destructible_recipe& b) -> bool
{
    return a.piece_count == b.piece_count && a.radial_rings == b.radial_rings && a.radial_sectors == b.radial_sectors &&
           a.slice_count == b.slice_count && a.brick_size == b.brick_size;
}
} // namespace

auto scale_piece_count(destructible_recipe recipe, float share, const math::vec3& size) -> destructible_recipe
{
    share = std::isfinite(share) ? std::clamp(share, 0.0f, 1.0f) : 1.0f;
    switch(recipe.pattern)
    {
        case fracture_pattern::radial:
        {
            // Rings times sectors: each takes the root of the share, so the pattern keeps its proportions.
            const float side = std::sqrt(share);
            recipe.radial_rings = scale_count(recipe.radial_rings, side, 1);
            recipe.radial_sectors = scale_count(recipe.radial_sectors, side, 3);
            break;
        }
        case fracture_pattern::slices:
            recipe.slice_count = scale_count(recipe.slice_count, share, 1);
            break;
        case fracture_pattern::bricks:
        {
            // Only the sides the model holds more than one brick across cut fewer when the brick grows along them.
            const auto spans = get_brick_spans(size, recipe.brick_size);
            const int sides = int(spans.x) + int(spans.y) + int(spans.z);
            const float grow = std::pow(std::max(share, 1e-4f), -1.0f / float(sides));
            for(int axis = 0; axis < 3; ++axis)
            {
                if(spans[axis])
                {
                    recipe.brick_size[axis] *= grow;
                }
            }
            break;
        }
        case fracture_pattern::uniform:
        case fracture_pattern::clustered:
        default:
            recipe.piece_count = scale_count(recipe.piece_count, share, 1);
            break;
    }
    return recipe;
}

auto cut_mesh_within(const source_mesh& mesh, const destructible_recipe& recipe, std::uint32_t max_pieces) -> result
{
    auto cut = cut_mesh(mesh, recipe);
    if(max_pieces == 0)
    {
        return cut;
    }
    auto last = recipe;
    const auto size = get_cut_size(mesh, recipe.get_cut_scale());
    float share = 1.0f;
    for(int attempt = 0; attempt < MAX_PIECE_LIMIT_CUTS && cut.pieces.size() > max_pieces; ++attempt)
    {
        share *= float(max_pieces) / float(cut.pieces.size()) * PIECE_LIMIT_AIM;
        auto fewer = scale_piece_count(recipe, share, size);
        if(cuts_same_pieces(fewer, last))
        {
            break;
        }
        auto fewer_cut = cut_mesh(mesh, fewer);
        if(fewer_cut.pieces.empty())
        {
            break;
        }
        cut = std::move(fewer_cut);
        last = std::move(fewer);
    }
    if(cut.pieces.size() > max_pieces)
    {
        cut.warnings.push_back(fmt::format("This build cuts at most {} pieces, but the recipe cuts {} at its fewest.",
                                           max_pieces,
                                           cut.pieces.size()));
    }
    return cut;
}

} // namespace unravel::fracture
